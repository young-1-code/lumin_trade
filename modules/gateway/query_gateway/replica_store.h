// query_gateway 只读副本(锚《通信数据结构设计》§2.5 恢复协议、裁决 5):
// 从 lumin.gw.fanout 逐帧重建母单/进度/T0/成交镜像,供 BFF/gRPC 查询。
// 单消费线程串行喂帧,故容器无锁;RESYNC_BEGIN 先清空、END 收尾 ——
// 清空在先保证「恢复期间的查询看到的是确定空集/重建集」,不会新旧混杂。
//
// 成交镜像只保留最近 kMaxFills 条(丢最旧并计数):查询侧是辅助视图,
// 权威状态在 trade_gateway 的 Redis 主快照;无上限会随交易时长老化。

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"

namespace lumin::gw {

class ReplicaStore {
 public:
    static constexpr size_t kMaxFills = 1024;

    // 返回 0 成功;kErrFrameCheck 表示帧体短于对应结构(协议违规)。
    int on_frame(const wire::MsgHeader& hdr, const void* body)
    {
        switch (static_cast<comm::MsgType>(hdr.msg_type)) {
            case comm::MsgType::kParentState:
                return upsert(hdr, body, parents_);
            case comm::MsgType::kCtrlAck:
                return upsert(hdr, body, ctrl_acks_);
            case comm::MsgType::kProgressSnapshot:
                return upsert(hdr, body, progress_);
            case comm::MsgType::kT0Event:
                return append_t0_event(hdr, body);
            case comm::MsgType::kResvEvent:
                return upsert_reservation(hdr, body);
            case comm::MsgType::kExecReport:
                return append_fill(hdr, body);
            case comm::MsgType::kResyncBegin:
                // 记录随后的 BEGIN 之后才到;先清掉旧副本,避免混入新快照。
                clear();
                resyncing_ = true;
                return 0;
            case comm::MsgType::kResyncEnd: {
                wire::ResyncMark mark{};
                if (hdr.body_len < sizeof(mark) || body == nullptr) {
                    return comm::kErrFrameCheck;
                }
                std::memcpy(&mark, body, sizeof(mark));
                resyncing_ = false;
                last_resync_count_ = mark.record_count;
                return 0;
            }
            default:
                return 0;  // heartbeat/未知类型:副本不关心
        }
    }

    const wire::ParentStateMsg* parent_state(uint64_t id) const { return find(parents_, id); }
    const wire::ProgressSnapshotMsg* progress(uint64_t id) const { return find(progress_, id); }
    // Query callers get the latest projection for an instance. ReportStream
    // uses t0_events() below, which retains each distinct event in order.
    const wire::T0EventMsg* t0_event(uint64_t id) const { return find(t0_events_latest_, id); }
    const wire::ResvEvent* reservation(uint64_t parent_id, uint8_t kind) const
    {
        const auto parent = reservations_.find(parent_id);
        if (parent == reservations_.end()) return nullptr;
        const auto event = parent->second.find(kind);
        return event == parent->second.end() ? nullptr : &event->second;
    }

    std::vector<wire::ParentStateMsg> parent_states() const {
        std::vector<wire::ParentStateMsg> result;
        result.reserve(parents_.size());
        for (const auto& entry : parents_) result.push_back(entry.second);
        return result;
    }

    std::vector<wire::ProgressSnapshotMsg> progress_snapshots() const {
        std::vector<wire::ProgressSnapshotMsg> result;
        result.reserve(progress_.size());
        for (const auto& entry : progress_) result.push_back(entry.second);
        return result;
    }

    std::vector<wire::CtrlAck> ctrl_acks() const {
        std::vector<wire::CtrlAck> result;
        result.reserve(ctrl_acks_.size());
        for (const auto& entry : ctrl_acks_) result.push_back(entry.second);
        return result;
    }

    std::vector<wire::T0EventMsg> t0_events() const {
        std::vector<wire::T0EventMsg> result;
        result.reserve(t0_event_history_.size());
        result.assign(t0_event_history_.begin(), t0_event_history_.end());
        return result;
    }

    std::vector<wire::ResvEvent> reservation_events() const {
        std::vector<wire::ResvEvent> result;
        for (const auto& parent : reservations_) {
            for (const auto& entry : parent.second) result.push_back(entry.second);
        }
        return result;
    }

    size_t fill_count() const { return fills_.size(); }
    const wire::ExecutionReport* fill_at(size_t i) const { return i < fills_.size() ? &fills_[i] : nullptr; }
    uint64_t dropped_fills() const { return dropped_fills_; }

    // ParentState/Progress/CtrlAck records do not carry an account id. Keep
    // the ownership learned from execution reports separately from the
    // bounded fill deque so account filtering remains correct after old fills
    // roll out of the read replica.
    uint32_t parent_account_id(uint64_t parent_id) const
    {
        const auto it = parent_accounts_.find(parent_id);
        return it == parent_accounts_.end() ? 0U : it->second;
    }

    bool resyncing() const { return resyncing_; }
    uint32_t last_resync_count() const { return last_resync_count_; }

    void clear()
    {
        parents_.clear();
        ctrl_acks_.clear();
        progress_.clear();
        t0_events_latest_.clear();
        t0_event_latest_ts_.clear();
        t0_event_history_.clear();
        t0_event_keys_.clear();
        reservations_.clear();
        parent_accounts_.clear();
        fills_.clear();
        fill_keys_.clear();
        fill_key_order_.clear();
        resyncing_ = false;
        last_resync_count_ = 0;
        // dropped_fills_ 是累计审计计数,不随 RESYNC 清零。
    }

 private:
    template <typename Msg>
    using Store = std::unordered_map<uint64_t, Msg>;

    template <typename Msg>
    static const Msg* find(const Store<Msg>& store, uint64_t id)
    {
        const auto it = store.find(id);
        return it == store.end() ? nullptr : &it->second;
    }

    template <typename Msg>
    static int upsert(const wire::MsgHeader& hdr, const void* body, Store<Msg>& store)
    {
        if (hdr.body_len < sizeof(Msg) || body == nullptr) {
            return comm::kErrFrameCheck;
        }
        Msg msg{};
        std::memcpy(&msg, body, sizeof(msg));
        // 键按消息类型不同:母单/进度用 parent_id,T0 用 instance_id。
        store[key_of(msg)] = msg;
        return 0;
    }

    static uint64_t key_of(const wire::ParentStateMsg& msg) { return msg.parent_id; }
    static uint64_t key_of(const wire::ProgressSnapshotMsg& msg) { return msg.parent_id; }
    static uint64_t key_of(const wire::CtrlAck& msg) { return msg.ctrl_id; }
    static uint64_t key_of(const wire::T0EventMsg& msg) { return msg.instance_id; }

    static std::string event_key(const wire::T0EventMsg& event)
    {
        // T0EventMsg is a frozen POD wire record. The producers zero-initialize
        // it, so the byte representation includes all event identity fields
        // (kind, timestamp, signal id and exposure values).
        return std::string(reinterpret_cast<const char*>(&event), sizeof(event));
    }

    static std::string fill_key(const wire::ExecutionReport& report)
    {
        // report_seq is the gateway-wide immutable identity. Older adapters
        // may omit it; retain exact-byte idempotency for those records.
        if (report.report_seq != 0) return "seq:" + std::to_string(report.report_seq);
        return "raw:" + std::string(reinterpret_cast<const char*>(&report), sizeof(report));
    }

    int append_t0_event(const wire::MsgHeader& hdr, const void* body)
    {
        if (hdr.body_len < sizeof(wire::T0EventMsg) || body == nullptr) {
            return comm::kErrFrameCheck;
        }
        wire::T0EventMsg event{};
        std::memcpy(&event, body, sizeof(event));
        const auto key = event_key(event);
        if (!t0_event_keys_.insert(key).second) {
            // Replay of the exact same event is harmless and must not create a
            // second signal count in downstream projections.
            return 0;
        }
        const auto latest = t0_event_latest_ts_.find(event.instance_id);
        // Keep the point-in-time query projection monotonic while retaining
        // every distinct event for ReportStream. A late signal must not roll a
        // newer exposure snapshot back to an older value.
        if (latest == t0_event_latest_ts_.end() || event.ts_ns >= latest->second) {
            t0_events_latest_[event.instance_id] = event;
            t0_event_latest_ts_[event.instance_id] = event.ts_ns;
        }
        t0_event_history_.push_back(event);
        if (t0_event_history_.size() > kMaxT0Events) {
            const auto oldest_key = event_key(t0_event_history_.front());
            t0_event_keys_.erase(oldest_key);
            t0_event_history_.pop_front();
        }
        return 0;
    }

    int upsert_reservation(const wire::MsgHeader& hdr, const void* body)
    {
        if (hdr.body_len < sizeof(wire::ResvEvent) || body == nullptr) {
            return comm::kErrFrameCheck;
        }
        wire::ResvEvent event{};
        std::memcpy(&event, body, sizeof(event));
        reservations_[event.parent_id][event.kind] = event;
        return 0;
    }

    int append_fill(const wire::MsgHeader& hdr, const void* body)
    {
        if (hdr.body_len < sizeof(wire::ExecutionReport) || body == nullptr) {
            return comm::kErrFrameCheck;
        }
        wire::ExecutionReport report{};
        std::memcpy(&report, body, sizeof(report));
        const auto key = fill_key(report);
        if (!fill_keys_.insert(key).second) {
            // A reconnect or RESYNC replay may deliver the same execution
            // report again. Keep the read replica idempotent by report_seq.
            return 0;
        }
        if (report.parent_id != 0 && report.acct_id != 0) {
            parent_accounts_[report.parent_id] = report.acct_id;
        }
        fills_.push_back(report);
        fill_key_order_.push_back(key);
        if (fills_.size() > kMaxFills) {
            fills_.pop_front();
            fill_keys_.erase(fill_key_order_.front());
            fill_key_order_.pop_front();
            ++dropped_fills_;
        }
        return 0;
    }

    Store<wire::ParentStateMsg> parents_;
    Store<wire::CtrlAck> ctrl_acks_;
    Store<wire::ProgressSnapshotMsg> progress_;
    static constexpr size_t kMaxT0Events = 4096;
    Store<wire::T0EventMsg> t0_events_latest_;
    std::unordered_map<uint64_t, int64_t> t0_event_latest_ts_;
    std::deque<wire::T0EventMsg> t0_event_history_;
    std::unordered_set<std::string> t0_event_keys_;
    std::map<uint64_t, std::map<uint8_t, wire::ResvEvent>> reservations_;
    std::unordered_map<uint64_t, uint32_t> parent_accounts_;
    std::deque<wire::ExecutionReport> fills_;
    std::unordered_set<std::string> fill_keys_;
    std::deque<std::string> fill_key_order_;
    uint64_t dropped_fills_ = 0;
    bool resyncing_ = false;
    uint32_t last_resync_count_ = 0;
};

}  // namespace lumin::gw
