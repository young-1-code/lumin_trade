// query_gateway 应用骨架(锚《通信数据结构设计》§2.5 恢复协议)：
// QueryGwApp 只编排 QueryTransport 与 QueryProjection，保持单线程 step() 驱动。
// 传输层负责 fanout 接线/重订阅，投影层负责 ReplicaStore、RESYNC 和查询快照。

#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include "gateway/query_gateway/query_projection.h"
#include "gateway/query_gateway/query_transport.h"

namespace lumin::gw {

struct QueryGwConfig {
    MemoryType type = MemoryType::Shared;
    std::string topic_suffix;
    Timing timing;
};

class QueryGwApp {
 public:
    using ReportSnapshot = QueryReportSnapshot;

    int init(const QueryGwConfig& cfg)
    {
        cfg_ = cfg;
        QueryTransportConfig transport_cfg;
        transport_cfg.type = cfg.type;
        transport_cfg.topic = std::string(kTopicGwFanout) + cfg.topic_suffix;
        transport_cfg.timing = cfg.timing;
        return transport_.init(transport_cfg);
    }

    // Thread 模式注入口(init 前调用)。
    void attach_fanout(void* shm) { transport_.attach_fanout(shm); }

    // 排空 fanout；检测到 trade_gateway boot 变化时先清投影，再重订阅，
    // 随后继续消费新一代帧。心跳本身不进入 ReplicaStore。
    int step(uint64_t now_mono_ns)
    {
        (void)now_mono_ns;  // 查询侧当前无定时动作，保留统一驱动签名
        Frame frame{};
        for (;;) {
            const int pop_result = transport_.pop_frame(frame);
            if (pop_result == channel_status::kWouldBlock) break;
            if (pop_result != 0) return pop_result;

            if (transport_.take_boot_changed()) {
                projection_.reset_for_boot(transport_.boot_id());
                const int resubscribe_result = transport_.resubscribe();
                if (resubscribe_result != 0) return resubscribe_result;
                continue;
            }

            const int apply_result = projection_.apply(frame.hdr, frame.body, transport_.boot_id());
            if (apply_result != 0) return apply_result;
        }
        return 0;
    }

    bool silent(uint64_t now_mono_ns) const { return transport_.silent(now_mono_ns); }
    uint64_t holes() const { return transport_.holes(); }
    uint64_t trade_boot_id() const { return projection_.trade_boot_id(); }
    const ReplicaStore& replica() const { return projection_.replica(); }
    size_t fill_count() const { return projection_.fill_count(); }
    ReportSnapshot reports_snapshot(uint64_t account_id = 0) const
    {
        return projection_.reports_snapshot(account_id);
    }
    uint64_t report_version() const { return projection_.report_version(); }
    void wait_for_report(uint64_t version, std::chrono::milliseconds timeout) const
    {
        projection_.wait_for_report(version, timeout);
    }

 private:
    QueryGwConfig cfg_{};
    QueryTransport transport_;
    QueryProjection projection_;
};

}  // namespace lumin::gw
