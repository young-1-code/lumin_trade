// trade-manager 的 byte_channel 接线。
//
// 命令通道是 SPSC：manager 是唯一生产者，gateway/strategy 是唯一消费者。
// 事件通道是 Shared 多订阅：manager 只做快速解帧和投影调用，数据库写入由
// repository 自己隔离。初始化可失败，返回 0 表示成功；对象不保证线程安全，
// 每个 publisher/subscriber 只能由一个线程使用。

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "spsc_channel.hpp"
#include "channel.hpp"
#pragma GCC diagnostic pop

#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "trade_manager/command/manager.h"
#include "trade_manager/projection/projector.h"

namespace lumin::trade_manager {

struct IpcConfig {
    std::string topic_suffix;
    gw::Timing timing{};
    // T0 is an optional process.  Keep its channel disabled by default so a
    // normal core startup does not block waiting for a process that is not
    // deployed on the host.
    bool enable_t0 = false;
};

class IpcTransport final : public OutboxTransport {
public:
    IpcTransport();
    ~IpcTransport() override;

    int init(const IpcConfig& config);
    int send(const OutboxRecord& outbox) override;
    bool initialized() const { return initialized_; }

private:
    gw::FramePublisher<SpscPublisher, SpscSubscriber> gateway_publisher_;
    gw::FramePublisher<SpscPublisher, SpscSubscriber> strategy_publisher_;
    gw::FramePublisher<SpscPublisher, SpscSubscriber> t0_publisher_;
    bool t0_enabled_ = false;
    bool initialized_ = false;
};

class IpcEventConsumer {
public:
    IpcEventConsumer();
    ~IpcEventConsumer();

    int init(const IpcConfig& config);
    // Non-blocking variant used by process supervisors.  It lets the
    // northbound gRPC service come up while downstream Shared channels are
    // still starting; callers can retry until it returns 0.
    int try_init(const IpcConfig& config);
    bool initialized() const { return initialized_; }
    size_t poll(TradeProjector& projector, size_t max_frames);
    uint64_t engine_holes() const { return engine_subscriber_.holes(); }
    uint64_t gateway_holes() const { return gateway_subscriber_.holes(); }
    uint64_t engine_boot_id() const { return engine_subscriber_.boot_id(); }
    uint64_t gateway_boot_id() const { return gateway_subscriber_.boot_id(); }
    bool stale() const { return stale_; }
    uint64_t resubscribe_count() const { return resubscribe_count_; }

private:
    bool recover_if_needed(uint64_t now_mono_ns);
    bool resubscribe_engine();
    bool resubscribe_t0();
    bool resubscribe_gateway();
    bool save_checkpoint(const StreamCheckpoint& checkpoint, TradeProjector& projector);
    bool consume_engine_frame(const gw::Frame& frame, TradeProjector& projector);
    bool consume_gateway_frame(const gw::Frame& frame, TradeProjector& projector);

    struct PendingFrame {
        int stream = -1;
        gw::Frame frame{};
        // Capture the cursor when the frame is popped. A producer restart or
        // delayed repository retry must not attach a newer boot to this frame.
        StreamCheckpoint checkpoint{};
    };

    gw::FrameSubscriber<Subscriber> engine_subscriber_;
    gw::FrameSubscriber<Subscriber> t0_subscriber_;
    gw::FrameSubscriber<Subscriber> gateway_subscriber_;
    bool t0_enabled_ = false;
    bool initialized_ = false;
    // Round-robin cursor across engine, optional T0, and gateway streams.
    // Without a cursor T0 events could be delayed indefinitely by a busy
    // engine or gateway stream.
    uint8_t next_stream_ = 0;
    std::string engine_topic_;
    std::string t0_topic_;
    std::string gateway_topic_;
    IpcConfig config_{};
    uint64_t last_recovery_mono_ns_ = 0;
    uint64_t resubscribe_count_ = 0;
    bool stale_ = false;
    // A frame is removed from byte_channel before repository I/O. Retain it
    // until both projection and checkpoint persistence succeed so a transient
    // MySQL/Redis failure cannot silently lose a report.
    std::optional<PendingFrame> pending_frame_;
};

}  // namespace lumin::trade_manager
