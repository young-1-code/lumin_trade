// query_gateway 应用骨架(锚《通信数据结构设计》§2.5 恢复协议):
// 单线程消费 lumin.gw.fanout,把投影帧喂给 ReplicaStore;检测到
// trade_gateway boot 变化时先清副本再重订阅 —— 新进程会重新对齐
// RESYNC 标记,旧副本必须作废,否则查询读到跨代脏数据。
//
// Thread/Shared 接线与 trade_gateway 一致:Shared 按 topic 重试订阅,
// Thread 由测试注入 shm 指针(重订阅时重新 attach 同一指针)。

#pragma once

#include <cstdint>
#include <string>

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
                replica_.clear();
                result = resubscribe_fanout();
                if (result != 0) {
                    return result;
                }
                continue;  // 心跳本身不进副本
            }
            result = replica_.on_frame(frame.hdr, frame.body);
            if (result != 0) {
                return result;
            }
        }
        return 0;
    }

    bool silent(uint64_t now_mono_ns) const { return fanout_.silent(now_mono_ns); }
    uint64_t holes() const { return fanout_.holes(); }
    uint64_t trade_boot_id() const { return fanout_.boot_id(); }
    const ReplicaStore& replica() const { return replica_; }
    size_t fill_count() const { return replica_.fill_count(); }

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
};

}  // namespace lumin::gw
