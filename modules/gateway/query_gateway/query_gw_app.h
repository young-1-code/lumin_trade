// query_gateway 应用骨架(锚《通信数据结构设计》§2.5 恢复协议):
// 单线程消费 lumin.gw.fanout,把投影帧喂给 ReplicaStore;检测到
// trade_gateway boot 变化时先清副本再重订阅 —— 新进程会重新对齐
// RESYNC 标记,旧副本必须作废,否则查询读到跨代脏数据。
//
// Thread/Shared 接线与 trade_gateway 一致:Shared 按 topic 重试订阅,
// Thread 由测试注入 shm 指针(重订阅时重新 attach 同一指针)。

#pragma once

#include <condition_variable>
#include <cstdint>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

// byte_channel 是只读依赖(独立仓库):-Wsign-compare 静默圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "gateway/common/topics.h"
#include "gateway/query_gateway/replica_store.h"

namespace lumin::gw {

struct QueryGwConfig {
    MemoryType type = MemoryType::Shared;
    std::string topic_suffix;
    Timing timing;
};

class QueryGwApp {
 public:
    struct ReportSnapshot {
        uint64_t boot_id = 0;
        // Increments whenever the fanout projection is replaced (trade boot
        // change or RESYNC_BEGIN). A report sequence is only monotonic within
        // one epoch, so consumers use this value to reset their cursors.
        uint64_t epoch = 0;
        std::vector<wire::ExecutionReport> reports;
        std::vector<wire::ParentStateMsg> parent_states;
        std::vector<wire::ProgressSnapshotMsg> progress_snapshots;
        std::vector<wire::CtrlAck> ctrl_acks;
        std::vector<wire::T0EventMsg> t0_events;
        std::vector<wire::ResvEvent> reservation_events;
    };

    int init(const QueryGwConfig& cfg)
    {
        cfg_ = cfg;
        fanout_topic_ = std::string(kTopicGwFanout) + cfg.topic_suffix;
        if (cfg.type == MemoryType::Thread) {
            if (fanout_shm_ == nullptr) {
                return comm::kErrInvalidSubscription;
            }
            return fanout_.attach(fanout_shm_, PopMode::kCopy, cfg.timing);
        }
        return fanout_.subscribe_retry(fanout_topic_, PopMode::kCopy, cfg.timing);
    }

    void attach_fanout(void* shm) { fanout_shm_ = shm; }

    // 排空 fanout;boot 变化(生产进程重启)立即清副本 + 重订阅,
    // 再继续消费后续帧(锚 §2.5:清空在重建之前)。
    int step(uint64_t now_mono_ns)
    {
        (void)now_mono_ns;  // 查询侧当前无定时动作,保留统一驱动签名
        Frame frame{};
        for (;;) {
            int result = fanout_.pop_frame(frame);
            if (result == channel_status::kWouldBlock) {
                break;
            }
            if (result != 0) {
                return result;
            }
            if (fanout_.take_boot_changed()) {
                {
                    std::lock_guard<std::mutex> lock(replica_mutex_);
                    trade_boot_id_ = fanout_.boot_id();
                    replica_.clear();
                    ++report_epoch_;
                    ++report_version_;
                }
                report_cv_.notify_all();
                result = resubscribe_fanout();
                if (result != 0) {
                    return result;
                }
                continue;  // 心跳本身不进副本
            }
            bool notify_report = false;
            {
                std::lock_guard<std::mutex> lock(replica_mutex_);
                trade_boot_id_ = fanout_.boot_id();
                result = replica_.on_frame(frame.hdr, frame.body);
                if (result == 0 && frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kResyncBegin)) {
                    ++report_epoch_;
                    ++report_version_;
                    notify_report = true;
                } else if (result == 0 &&
                           (frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kExecReport) ||
                            frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kCtrlAck) ||
                            frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kParentState) ||
                            frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kProgressSnapshot) ||
                            frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kT0Event) ||
                            frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kResvEvent))) {
                    ++report_version_;
                    notify_report = true;
                }
            }
            if (notify_report) report_cv_.notify_all();
            if (result != 0) {
                return result;
            }
        }
        return 0;
    }

    bool silent(uint64_t now_mono_ns) const { return fanout_.silent(now_mono_ns); }
    uint64_t holes() const { return fanout_.holes(); }
    uint64_t trade_boot_id() const
    {
        std::lock_guard<std::mutex> lock(replica_mutex_);
        return trade_boot_id_;
    }
    const ReplicaStore& replica() const { return replica_; }
    size_t fill_count() const
    {
        std::lock_guard<std::mutex> lock(replica_mutex_);
        return replica_.fill_count();
    }

    // Copy the current report projection for a gRPC stream. The copy keeps
    // the stream writer independent from the single consumer step thread.
    ReportSnapshot reports_snapshot(uint64_t account_id = 0) const
    {
        std::lock_guard<std::mutex> lock(replica_mutex_);
        ReportSnapshot result;
        result.boot_id = trade_boot_id_;
        result.epoch = report_epoch_;
        result.reports.reserve(replica_.fill_count());
        std::unordered_set<uint64_t> authorized_parents;
        for (size_t i = 0; i < replica_.fill_count(); ++i) {
            const auto* report = replica_.fill_at(i);
            if (report != nullptr && (account_id == 0 || report->acct_id == account_id)) {
                result.reports.push_back(*report);
                if (report->parent_id != 0) authorized_parents.insert(report->parent_id);
            }
        }
        // ParentState/Progress/CtrlAck have no account_id in the frozen wire
        // layout. For an account-scoped request, fail closed unless the parent
        // has already appeared in an account-scoped execution report. The
        // unscoped internal stream still receives the complete projection.
        if (account_id == 0) {
            result.parent_states = replica_.parent_states();
            result.progress_snapshots = replica_.progress_snapshots();
            result.ctrl_acks = replica_.ctrl_acks();
            result.t0_events = replica_.t0_events();
            result.reservation_events = replica_.reservation_events();
        } else {
            for (const auto& state : replica_.parent_states()) {
                if (authorized_parents.contains(state.parent_id) ||
                    replica_.parent_account_id(state.parent_id) == account_id) {
                    result.parent_states.push_back(state);
                }
            }
            for (const auto& progress : replica_.progress_snapshots()) {
                if (authorized_parents.contains(progress.parent_id) ||
                    replica_.parent_account_id(progress.parent_id) == account_id) {
                    result.progress_snapshots.push_back(progress);
                }
            }
            for (const auto& ack : replica_.ctrl_acks()) {
                if (authorized_parents.contains(ack.entity_id) ||
                    replica_.parent_account_id(ack.entity_id) == account_id) {
                    result.ctrl_acks.push_back(ack);
                }
            }
            for (const auto& event : replica_.t0_events()) {
                if (authorized_parents.contains(event.instance_id) ||
                    replica_.parent_account_id(event.instance_id) == account_id) {
                    result.t0_events.push_back(event);
                }
            }
            for (const auto& event : replica_.reservation_events()) {
                if (authorized_parents.contains(event.parent_id) ||
                    replica_.parent_account_id(event.parent_id) == account_id) {
                    result.reservation_events.push_back(event);
                }
            }
        }
        return result;
    }

    uint64_t report_version() const
    {
        std::lock_guard<std::mutex> lock(replica_mutex_);
        return report_version_;
    }

    void wait_for_report(uint64_t version, std::chrono::milliseconds timeout) const
    {
        std::unique_lock<std::mutex> lock(replica_mutex_);
        report_cv_.wait_for(lock, timeout, [this, version] { return report_version_ > version; });
    }

 private:
    int resubscribe_fanout()
    {
        if (cfg_.type == MemoryType::Thread) {
            // Thread 通道没有 topic:重新接同一块 shm 即重订阅。
            return fanout_.attach(fanout_shm_, PopMode::kCopy, cfg_.timing);
        }
        return fanout_.resubscribe(fanout_topic_, cfg_.timing);
    }

    QueryGwConfig cfg_{};
    std::string fanout_topic_;
    FrameSubscriber<Subscriber> fanout_;
    ReplicaStore replica_;
    void* fanout_shm_ = nullptr;
    mutable std::mutex replica_mutex_;
    mutable std::condition_variable report_cv_;
    uint64_t report_version_ = 0;
    uint64_t trade_boot_id_ = 0;
    uint64_t report_epoch_ = 0;
};

}  // namespace lumin::gw
