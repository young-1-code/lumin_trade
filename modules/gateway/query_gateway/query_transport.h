// query_gateway 传输层：只负责 fanout 通道的接线、取帧和重订阅。
//
// 该层与 QueryProjection 解耦，便于 Thread 测试接线、Shared 进程订阅以及
// 后续替换传输实现。恢复策略由 QueryGwApp 编排：检测到 boot 变化后先让
// projection 清空，再调用 resubscribe() 重新接入同一条 fanout。

#pragma once

#include <cstdint>
#include <string>

// byte_channel 是只读依赖(独立仓库)：-Wsign-compare 静默圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "gateway/common/frame_subscriber.h"
#include "gateway/common/topics.h"

namespace lumin::gw {

struct QueryTransportConfig {
    MemoryType type = MemoryType::Shared;
    std::string topic;
    Timing timing;
};

class QueryTransport {
 public:
    // Thread 模式必须先 attach_fanout；Shared 模式按 topic 重试订阅，直到
    // trade_gateway 创建 fanout 通道。
    int init(const QueryTransportConfig& cfg)
    {
        cfg_ = cfg;
        if (cfg.type == MemoryType::Thread) {
            if (fanout_shm_ == nullptr) return comm::kErrInvalidSubscription;
            return fanout_.attach(fanout_shm_, PopMode::kCopy, cfg.timing);
        }
        return fanout_.subscribe_retry(cfg.topic, PopMode::kCopy, cfg.timing);
    }

    // Thread 模式注入口(init 前调用)。
    void attach_fanout(void* shm) { fanout_shm_ = shm; }

    int pop_frame(Frame& frame) { return fanout_.pop_frame(frame); }

    // boot 变化后由 QueryGwApp 在清理副本之后调用。Thread 模式重新 attach
    // 同一块共享内存；Shared 模式按原 topic 重试订阅。
    int resubscribe()
    {
        if (cfg_.type == MemoryType::Thread) {
            return fanout_.attach(fanout_shm_, PopMode::kCopy, cfg_.timing);
        }
        return fanout_.resubscribe(cfg_.topic, cfg_.timing);
    }

    bool take_boot_changed() { return fanout_.take_boot_changed(); }
    uint64_t boot_id() const { return fanout_.boot_id(); }
    bool silent(uint64_t now_mono_ns) const { return fanout_.silent(now_mono_ns); }
    uint64_t holes() const { return fanout_.holes(); }

 private:
    QueryTransportConfig cfg_{};
    FrameSubscriber<Subscriber> fanout_;
    void* fanout_shm_ = nullptr;
};

}  // namespace lumin::gw
