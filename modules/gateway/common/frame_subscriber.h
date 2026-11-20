// 帧订阅器(锚《通信数据结构设计》§2.2 两段式取帧/seq/boot、§2.5 订阅重试):
// 把「订阅(含重试) + 两段式取帧 + 帧校验 + seq 空洞/boot 变化/静默跟踪」
// 收敛到一个 header-only 模板,网关两个消费者(trade_gateway 的 eng.evt/md、
// query_gateway 的 fanout)复用同一实现。帧编解码一律走 comm::wire。
//
// 两段式取帧口径复用 comm test_channel_roundtrip:byte_channel 是无边界
// 字节流,先取 40B 帧头读 body_len,再按长度取体。环形缓冲不支持回滚:
// 致命帧(校验/版本失败)已消费的字节保持消费,调用方收到致命码后必须
// 停止消费循环,由 App 记日志并拒绝继续(锚 §2.5 首帧校验=拒绝启动)。

#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

// byte_channel 是只读依赖(独立仓库):其头在内核启用 -Wsign-compare 时会
// 报历史告警。静默范围圈定在 include 处,本模板与消费方自有代码仍受
// 三告警旗全量约束(与 FramePublisher 同一做法)。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/topics.h"

namespace lumin::gw {

// 取帧方式:kCopy 用 try_pop 拷贝(md.snapshot);kPopLock 用 try_pop_lock
// 零拷贝锁读后 pop_unlock(大帧/低延迟通道)。两者不可在同一订阅实例混用。
enum class PopMode : uint8_t { kCopy = 0, kPopLock = 1 };

struct Frame {
    wire::MsgHeader hdr{};
    char body[kMaxFrameBody]{};
    uint16_t body_len = 0;
};

// ChannelSub: SpscSubscriber(Thread 模式/单播) 或 Subscriber(Shared 模式/
// 多播),二者在 subscribe(void*)/subscribe(topic)/try_pop/try_pop_lock/
// pop_unlock/unsubscribe/enable_pop_lock_mode 上同形(已实读核验)。
template <typename ChannelSub>
class FrameSubscriber {
 public:
    static constexpr int kMaxFrameSize = wire::kFrameHeaderSize + kMaxFrameBody;

    void unsubscribe() { sub_.unsubscribe(); }

    // Thread 模式接线:调用方把生产者的 shared_memory() 指针注入。
    // 计划 Task 3 Interfaces 原文写的是 attach(ChannelSub&, topic, ...),
    // 但 Thread 模式按指针订阅、没有 topic 语义,Task 4 的 attach_engine(void*)
    // 也按指针注入 —— 这里以可实现的契约为准(见 ledger 裁决)。
    int attach(void* shared_memory, PopMode mode, const Timing& timing)
    {
        if (!timing.valid()) {
            return comm::kErrInvalidSubscription;
        }
        timing_ = timing;
        mode_ = mode;
        // 支持重订阅:先解除旧接线,失败不影响后续 subscribe(默认构造也安全)。
        sub_.unsubscribe();
        if (sub_.subscribe(shared_memory) != channel_status::kOk) {
            return comm::kErrInvalidSubscription;
        }
        return enable_mode_and_reset();
    }

    // Shared 模式:topic 尚未出现时按 retry_ms 周期重试,不设上限
    // (锚 §2.5「重试直至出现」)。返回 0 表示已订阅;pop-lock 启用失败
    // 返回 kErrInvalidSubscription。
    int subscribe_once(const std::string& topic, PopMode mode, const Timing& timing)
    {
        if (!timing.valid()) {
            return comm::kErrInvalidSubscription;
        }
        timing_ = timing;
        mode_ = mode;
        sub_.unsubscribe();
        if (sub_.subscribe(topic) != channel_status::kOk) {
            return comm::kErrInvalidSubscription;
        }
        return enable_mode_and_reset();
    }

    int subscribe_retry(const std::string& topic, PopMode mode, const Timing& timing)
    {
        if (!timing.valid()) {
            return comm::kErrInvalidSubscription;
        }
        for (;;) {
            if (subscribe_once(topic, mode, timing) == 0) return 0;
            std::this_thread::sleep_for(std::chrono::milliseconds(timing_.retry_ms));
        }
    }

    // 取一帧:0 取到;channel_status::kWouldBlock 无完整帧(可重试);
    // 51003/51004 致命(已消费字节不回滚,调用方必须停循环)。
    int pop_frame(Frame& out)
    {
        char header_bytes[wire::kFrameHeaderSize];
        const int header_result = read_bytes(header_bytes, wire::kFrameHeaderSize);
        if (header_result != 0) {
            return header_result;
        }
        wire::MsgHeader peek{};
        std::memcpy(&peek, header_bytes, sizeof(peek));
        if (peek.body_len > kMaxFrameBody) {
            return comm::kErrFrameCheck;
        }

        char frame[kMaxFrameSize];
        std::memcpy(frame, header_bytes, sizeof(header_bytes));
        if (peek.body_len > 0) {
            if (read_bytes(frame + wire::kFrameHeaderSize, peek.body_len) != 0) {
                // 头已消费且无法回滚:环形缓冲已失步,按致命帧处理。
                return comm::kErrFrameCheck;
            }
        }

        const char* decoded_body = nullptr;
        const int result = wire::decode_frame(frame, wire::kFrameHeaderSize + peek.body_len, out.hdr, decoded_body);
        if (result != 0) {
            return result;
        }
        std::memcpy(out.body, decoded_body, out.hdr.body_len);
        out.body_len = out.hdr.body_len;
        track(out);
        return 0;
    }

    // 静默告警:从 attach/上次取帧起超过 silence_ms 没有帧(锚 §2.2)。
    bool silent(uint64_t now_mono_ns) const
    {
        const uint64_t threshold = static_cast<uint64_t>(timing_.silence_ms) * kNanosPerMilli;
        // 调用方 now 在 step 入口取得,可能早于本步内 pop 刷新的 last_frame;
        // 无符号相减会回绕成极大值,误报静默。时钟更早视为「尚未经过时间」。
        if (now_mono_ns < last_frame_mono_) {
            return false;
        }
        return now_mono_ns - last_frame_mono_ >= threshold;
    }

    uint64_t holes() const { return holes_; }
    uint64_t boot_id() const { return boot_id_; }

    // boot 变化是一次性事件:读到即清除,避免 App 每轮重复发 RESYNC。
    bool take_boot_changed()
    {
        const bool changed = boot_changed_;
        boot_changed_ = false;
        return changed;
    }

    // 重订阅循环(锚 §2.5):query_gateway 在 fanout boot 变化后先清副本、
    // 再重订阅;沿用上次 PopMode。
    int resubscribe(const std::string& topic, const Timing& timing)
    {
        sub_.unsubscribe();
        return subscribe_retry(topic, mode_, timing);
    }

 private:
    static constexpr uint64_t kNanosPerMilli = 1'000'000ULL;

    // 0 成功;kWouldBlock 无数据;kErrChannelUnavailable 通道错误。
    // pop-lock 的 try_pop_lock 用 nullptr 同时表达「无数据」与「不可用」,
    // 这里统一按可重试处理(与 kCopy 的 kWouldBlock 对齐)。
    int read_bytes(char* dst, int len)
    {
        if (mode_ == PopMode::kCopy) {
            const int result = sub_.try_pop(dst, len);
            if (result == channel_status::kOk) {
                return 0;
            }
            if (result == channel_status::kWouldBlock) {
                return channel_status::kWouldBlock;
            }
            return comm::kErrChannelUnavailable;
        }
        const char* src = sub_.try_pop_lock(len);
        if (src == nullptr) {
            return channel_status::kWouldBlock;
        }
        std::memcpy(dst, src, static_cast<size_t>(len));
        return sub_.pop_unlock() == channel_status::kOk ? 0 : comm::kErrChannelUnavailable;
    }

    int enable_mode_and_reset()
    {
        if (mode_ == PopMode::kPopLock && sub_.enable_pop_lock_mode(kMaxFrameSize) != channel_status::kOk) {
            sub_.unsubscribe();
            return comm::kErrInvalidSubscription;
        }
        // 每次(重)订阅从当前流位置重新记账;holes_ 是累计审计值,
        // boot_id_ 保留以便重订阅后仍能识别对端重启。
        last_seq_ = 0;
        has_seq_ = false;
        last_frame_mono_ = get_ns_monotonic();
        return 0;
    }

    void track(const Frame& frame)
    {
        bool boot_changed_now = false;
        if (frame.hdr.msg_type == static_cast<uint16_t>(comm::MsgType::kHeartbeat) &&
            frame.body_len == sizeof(wire::HeartbeatBody)) {
            wire::HeartbeatBody heartbeat{};
            std::memcpy(&heartbeat, frame.body, sizeof(heartbeat));
            if (boot_id_ == 0) {
                boot_id_ = heartbeat.boot_id;
            } else if (heartbeat.boot_id != boot_id_) {
                boot_id_ = heartbeat.boot_id;
                boot_changed_ = true;
                boot_changed_now = true;
            }
        }

        // boot 变化时 seq 会随新进程重置,跨 boot 的 gap 无意义,跳过该帧。
        if (has_seq_ && !boot_changed_now) {
            const int64_t gap = wire::seq_gap(last_seq_, frame.hdr.seq);
            if (gap > 0) {
                holes_ += static_cast<uint64_t>(gap);
            }
        }
        last_seq_ = frame.hdr.seq;
        has_seq_ = true;
        last_frame_mono_ = get_ns_monotonic();
    }

    ChannelSub sub_;
    Timing timing_{};
    PopMode mode_ = PopMode::kCopy;
    uint64_t last_seq_ = 0;
    bool has_seq_ = false;
    uint64_t holes_ = 0;
    uint64_t boot_id_ = 0;
    bool boot_changed_ = false;
    uint64_t last_frame_mono_ = 0;
};

}  // namespace lumin::gw
