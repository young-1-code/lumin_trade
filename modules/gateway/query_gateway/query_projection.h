// query_gateway 查询投影层：把 fanout 帧重建为只读 ReplicaStore。
//
// 投影层不依赖具体 IPC 实现，只处理 wire 帧、恢复 epoch/version 和查询
// 快照。所有写入仍由 QueryGwApp 的单线程 step() 串行调用；读侧通过锁复制
// 快照，gRPC 工作线程不会直接访问正在变更的副本。

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "comm/id_registry.h"
#include "gateway/query_gateway/replica_store.h"

namespace lumin::gw {

struct QueryReportSnapshot {
    uint64_t boot_id = 0;
    // RESYNC_BEGIN 或 trade_gateway boot 变化会推进 epoch；report_seq 只在
    // 当前 epoch 内有序，调用方必须在 epoch 变化时重置游标。
    uint64_t epoch = 0;
    std::vector<wire::ExecutionReport> reports;
    std::vector<wire::ParentStateMsg> parent_states;
    std::vector<wire::ProgressSnapshotMsg> progress_snapshots;
    std::vector<wire::CtrlAck> ctrl_acks;
    std::vector<wire::T0EventMsg> t0_events;
    std::vector<wire::ResvEvent> reservation_events;
};

class QueryProjection {
 public:
    // 应用一帧并更新 report version。返回 0 表示成功，非零表示帧体不符合
    // wire 契约。boot_id 由传输层跟踪，非零时同步到查询快照。
    int apply(const wire::MsgHeader& hdr, const void* body, uint64_t boot_id)
    {
        bool notify = false;
        int result = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (boot_id != 0) trade_boot_id_ = boot_id;
            result = replica_.on_frame(hdr, body);
            if (result == 0 && hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kResyncBegin)) {
                ++report_epoch_;
                ++report_version_;
                notify = true;
            } else if (result == 0 && is_report_update(hdr.msg_type)) {
                ++report_version_;
                notify = true;
            }
        }
        if (notify) report_cv_.notify_all();
        return result;
    }

    // 对端 boot 变化时必须先清副本，再让 transport 重订阅。版本与 epoch
    // 同时推进，使 gRPC 客户端丢弃旧游标并重新读取当前投影。
    void reset_for_boot(uint64_t boot_id)
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            trade_boot_id_ = boot_id;
            replica_.clear();
            ++report_epoch_;
            ++report_version_;
        }
        report_cv_.notify_all();
    }

    QueryReportSnapshot reports_snapshot(uint64_t account_id = 0) const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        QueryReportSnapshot result;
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
        // ParentState/Progress/CtrlAck 本身没有 account_id。账户过滤采用
        // fail-closed 规则：只有成交回报已经确认过 parent 所属账户才返回。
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
        std::lock_guard<std::mutex> lock(mutex_);
        return report_version_;
    }

    void wait_for_report(uint64_t version, std::chrono::milliseconds timeout) const
    {
        std::unique_lock<std::mutex> lock(mutex_);
        report_cv_.wait_for(lock, timeout, [this, version] { return report_version_ > version; });
    }

    uint64_t trade_boot_id() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return trade_boot_id_;
    }

    size_t fill_count() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return replica_.fill_count();
    }

    // 仅供单线程测试/诊断读取。并发查询应使用 reports_snapshot()。
    const ReplicaStore& replica() const { return replica_; }

 private:
    static bool is_report_update(uint16_t msg_type)
    {
        switch (static_cast<comm::MsgType>(msg_type)) {
            case comm::MsgType::kExecReport:
            case comm::MsgType::kCtrlAck:
            case comm::MsgType::kParentState:
            case comm::MsgType::kProgressSnapshot:
            case comm::MsgType::kT0Event:
            case comm::MsgType::kResvEvent:
                return true;
            default:
                return false;
        }
    }

    ReplicaStore replica_;
    mutable std::mutex mutex_;
    mutable std::condition_variable report_cv_;
    uint64_t report_version_ = 0;
    uint64_t trade_boot_id_ = 0;
    uint64_t report_epoch_ = 0;
};

}  // namespace lumin::gw
