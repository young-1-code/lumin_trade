// 帧发布器(锚《通信数据结构设计》§2.2 帧/心跳/seq、§2.5 通道生命周期):
// 把「建通道 + 陈旧 shm 恢复 + 统一帧推送 + 心跳 + 拥塞超时」收敛到一个
// header-only 模板,两个生产者进程(trade_gateway 的 reports/fanout)复用同一
// 实现。帧编解码一律走 comm::wire(Global Constraint),本文件不重实现帧逻辑。
//
// 时钟口径(锚 §1.3):本地节奏判定用 CLOCK_MONOTONIC(get_ns_monotonic),
// 帧内 ts_ns 由 wire::make_header 取 epoch_ns_now —— 两者不可混用。

#pragma once

#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

// byte_channel 是只读依赖(独立仓库):其头在内核启用 -Wsign-compare 时会
// 报历史告警。把静默范围圈定在 include 处,本模板与消费方自有代码仍受
// 三告警旗全量约束(与 comm test_channel_roundtrip 同一做法)。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/boot.h"
#include "gateway/common/topics.h"

namespace lumin::gw {

// 本地节奏参数(锚 §1.3:monotonic 只在进程内计时,不上传输)。默认值即锚
// §2.2/§2.5 口径;测试注入小值加速。T3/T4/T5 通过 Config 复用本结构。
struct Timing {
    int64_t heartbeat_ms = 1000;      // 生产者心跳间隔(§2.2)
    int64_t silence_ms = 3000;        // 消费端静默判活阈值(§2.2)
    int64_t push_timeout_ms = 200;    // 推送拥塞自旋上限(§2.2)
    int64_t retry_ms = 100;           // 订阅重试周期(§2.5)
    int64_t probe_silence_ms = 3000;  // 陈旧 shm 探测窗口(§2.5)

    // Configuration values are converted to unsigned nanoseconds by the
    // channel helpers.  Reject zero/negative values at process startup so a
    // malformed TOML cannot turn a retry loop into a busy spin or disable a
    // congestion timeout through integer wraparound.
    bool valid() const
    {
        return heartbeat_ms > 0 && silence_ms > 0 && push_timeout_ms > 0 &&
               retry_ms > 0 && probe_silence_ms > 0;
    }
};

namespace detail {

// 与 byte_channel MemoryRegion::make_shared_path 同构。该函数是私有成员,
// 无法直接复用;共享内存路径规则(默认前缀 + "/" + topic)是库的稳定契约,
// 这里按同一规则重建,避免为 unlink 去改只读依赖。
inline std::string shared_path_for_topic(const std::string& topic)
{
    const std::string prefix = shared_memory_prefix();
    if (prefix.empty() || topic.empty()) {
        return {};
    }
    return prefix.back() == '/' ? prefix + topic : prefix + "/" + topic;
}

}  // namespace detail

// ChannelPub: Pulisher(多订阅/后台线程) 或 SpscPublisher(单订阅/无后台线程);
// ChannelSub: Subscriber 或 SpscSubscriber,仅用于陈旧探测。两组类在
// create/try_push/shared_memory 与 subscribe/try_pop 上同形(已实读核验)。
template <typename ChannelPub, typename ChannelSub>
class FramePublisher {
 public:
    static constexpr size_t kMaxFrameSize = wire::kFrameHeaderSize + kMaxFrameBody;

    // 建通道;Shared 模式遇到已存在 topic 时先探测是否存活(§2.5):
    //   - 探测窗口内收到任何字节 → 活通道,拒绝启动(双实例保护);
    //   - 订阅失败或窗口内静默 → 判定陈旧,unlink 后重建。
    // Thread 模式不会返回 kAlreadyExists,直接成功。
    int create_or_recover(int buffer_size, const std::string& topic, MemoryType type, const Timing& timing)
    {
        if (!timing.valid()) {
            return comm::kErrInvalidSubscription;
        }
        timing_ = timing;
        if (boot_id_ == 0) {
            boot_id_ = generate_boot_id();
        }
        int result = pub_.create(buffer_size, topic, type);
        if (result == channel_status::kOk) {
            reset_counters();
            return 0;
        }
        if (result != channel_status::kAlreadyExists || type != MemoryType::Shared) {
            return comm::kErrChannelUnavailable;
        }
        // 只有「确认陈旧」才允许 unlink 覆盖。活通道与无法探测(订阅槽已满等)
        // 都必须 fail closed:无法监听不等于对端已死,覆盖会截断活进程的数据面。
        if (probe_channel(topic, timing.probe_silence_ms) != ProbeResult::kStale) {
            return comm::kErrChannelUnavailable;
        }
        const std::string path = detail::shared_path_for_topic(topic);
        if (!path.empty()) {
            ::unlink(path.c_str());
        }
        result = pub_.create(buffer_size, topic, type);
        if (result != channel_status::kOk) {
            return comm::kErrChannelUnavailable;
        }
        reset_counters();
        return 0;
    }

    // 生产者主动发帧:seq 由本实例维护(通道内单调,§2.2),失败不推进。
    int push(uint16_t msg_type, uint32_t src_id, const void* body, uint16_t body_len)
    {
        const uint64_t next_seq = seq_ + 1;
        wire::MsgHeader hdr = wire::make_header(static_cast<comm::MsgType>(msg_type), body_len, src_id, next_seq);
        wire::finalize_crc32(hdr, body);
        const int result = encode_and_push(hdr, body);
        if (result == 0) {
            seq_ = next_seq;
        }
        return result;
    }

    // 投影/转发用:帧头由调用方给定并原样编码(裁决 1:0x02xx 与 0x0105–0x0107
    // 投影到 fanout 时保留 msg_type/src_id/ts_ns,seq 由 fanout 通道重编)。
    // 成功后同步 seq_,使 last_seq() 仍能反映该通道最后发出的序号。
    int push_raw(const wire::MsgHeader& hdr, const void* body, uint16_t body_len)
    {
        // 长度以 hdr.body_len 为唯一权威(调用方已 finalize CRC);形参按
        // 计划契约保留,避免出现第二个真源。
        (void)body_len;
        const int result = encode_and_push(hdr, body);
        if (result == 0) {
            seq_ = hdr.seq;
        }
        return result;
    }

    // 到期才补心跳(裁决 3:心跳也参与通道 seq;业务帧刷新 last_frame_mono)。
    // 注入 now_mono_ns 便于测试;生产方传 get_ns_monotonic()。
    int send_heartbeat_if_due(uint64_t now_mono_ns)
    {
        const uint64_t interval = static_cast<uint64_t>(timing_.heartbeat_ms) * kNanosPerMilli;
        // 调用方 now 在 step 入口取得,可能早于本轮业务 push 刷新的
        // last_frame_mono;无符号相减会回绕成极大值,误判到期并每轮发心跳。
        if (now_mono_ns < last_frame_mono_ || now_mono_ns - last_frame_mono_ < interval) {
            return 0;
        }
        wire::HeartbeatBody body{boot_id_, 0};
        const int result = push(static_cast<uint16_t>(comm::MsgType::kHeartbeat), src_id_, &body, sizeof(body));
        if (result == 0) {
            // push 内部用真实单调钟刷新,这里用调用方时钟覆盖,保证注入时钟
            // 的测试语义与生产(get_ns_monotonic 传入)一致。
            last_frame_mono_ = now_mono_ns;
        }
        return result;
    }

    uint64_t boot_id() const { return boot_id_; }
    uint64_t last_seq() const { return seq_; }
    uint64_t congestion_count() const { return congestion_count_; }
    void* shm() const { return pub_.shared_memory(); }

    // 进程级 boot_id 与 src_id 装配口:同一进程的多个生产者应共享一个
    // boot_id(boot.h 约定),非网关角色(引擎/行情)模拟时改 src_id。
    void set_boot_id(uint64_t boot_id) { boot_id_ = boot_id; }
    void set_src_id(uint32_t src_id) { src_id_ = src_id; }

 private:
    static constexpr uint64_t kNanosPerMilli = 1'000'000ULL;

    void reset_counters()
    {
        seq_ = 0;
        last_frame_mono_ = 0;
        congestion_count_ = 0;
    }

    enum class ProbeResult : uint8_t {
        kAlive,        // 探测窗口内收到帧:对端存活,拒绝启动
        kStale,        // 探测窗口内无帧且能 attach:判定陈旧,可 unlink 重建
        kUnprobeable,  // 无法 attach(如订阅槽已满):无法判断,拒绝启动
    };

    // 只读 1 字节做存活探测:探测者不解析帧,读多少都不影响语义;1 字节
    // 保证任何合法帧(最小 40B 头)一到达就能立即判定,不会因帧体未齐而空等。
    ProbeResult probe_channel(const std::string& topic, int64_t silence_ms)
    {
        ChannelSub probe;
        if (probe.subscribe(topic) != channel_status::kOk) {
            // 订阅槽耗尽等情况下 attach 失败:通道可能存在且存活,不能当作陈旧。
            return ProbeResult::kUnprobeable;
        }
        const uint64_t deadline = get_ns_monotonic() + static_cast<uint64_t>(silence_ms) * kNanosPerMilli;
        bool alive = false;
        char byte = 0;
        while (get_ns_monotonic() < deadline) {
            const int result = probe.try_pop(&byte, 1);
            if (result == channel_status::kOk) {
                alive = true;
                break;
            }
            if (result != channel_status::kWouldBlock) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        probe.unsubscribe();
        return alive ? ProbeResult::kAlive : ProbeResult::kStale;
    }

    int encode_and_push(const wire::MsgHeader& hdr, const void* body)
    {
        char frame[kMaxFrameSize];
        size_t frame_len = 0;
        int result = wire::encode_frame(frame, sizeof(frame), hdr, body, &frame_len);
        if (result != 0) {
            return result;
        }
        const uint64_t timeout = static_cast<uint64_t>(timing_.push_timeout_ms) * kNanosPerMilli;
        const uint64_t deadline = get_ns_monotonic() + timeout;
        for (;;) {
            result = pub_.try_push(frame, static_cast<int>(frame_len));
            if (result == channel_status::kOk) {
                last_frame_mono_ = get_ns_monotonic();
                return 0;
            }
            if (result != channel_status::kWouldBlock) {
                return comm::kErrChannelUnavailable;
            }
            if (get_ns_monotonic() >= deadline) {
                ++congestion_count_;
                return comm::kErrChannelTimeout;
            }
            std::this_thread::yield();
        }
    }

    ChannelPub pub_;
    Timing timing_{};
    uint64_t seq_ = 0;
    uint64_t boot_id_ = 0;
    uint32_t src_id_ = comm::kSrcGateway;
    uint64_t last_frame_mono_ = 0;
    uint64_t congestion_count_ = 0;
};

}  // namespace lumin::gw
