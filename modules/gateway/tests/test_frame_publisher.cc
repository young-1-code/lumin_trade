// frame_publisher 集成测试(计划 Task 2 / 锚 §2.2·§2.5):
// 1) Thread 模式往返:seq 从 1 起单调、msg_type/src_id/body 逐字节还原;
// 2) 心跳注入单调钟:到期才发,间隔内不产生帧;
// 3) 拥塞:无消费者的小通道写满后,下一次 push 超时并累计拥塞计数;
// 4) Shared 模式陈旧 shm 两分支:活通道(probe 期内有帧)拒绝启动,
//    静默通道 unlink 后重建成功。

#include <unistd.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

// byte_channel 只读依赖的 -Wsign-compare 告警圈定在 include 处(同 comm
// test_channel_roundtrip 口径),自有测试代码仍受全量告警约束。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/topics.h"

namespace {

using lumin::comm::kSrcGateway;
using lumin::comm::MsgType;
using lumin::gw::FramePublisher;
using lumin::gw::Timing;
using lumin::wire::MsgHeader;

constexpr int kCapacity = 1 << 16;

// 两段式取帧:byte_channel 是无边界字节流,先弹 40B 帧头拿 body_len,
// 再按长度弹体;拼成连续帧后交给 decode_frame 做 magic/version/crc 全量校验。
template <typename Sub>
bool pop_and_decode(Sub& sub, MsgHeader& hdr, char* body, uint16_t& body_len)
{
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    if (sub.try_pop(frame, static_cast<int>(lumin::wire::kFrameHeaderSize)) != channel_status::kOk) {
        return false;
    }
    std::memcpy(&hdr, frame, lumin::wire::kFrameHeaderSize);
    if (hdr.body_len > lumin::gw::kMaxFrameBody) {
        return false;
    }
    if (hdr.body_len > 0 && sub.try_pop(frame + lumin::wire::kFrameHeaderSize, hdr.body_len) != channel_status::kOk) {
        return false;
    }
    const char* decoded = nullptr;
    if (lumin::wire::decode_frame(frame, lumin::wire::kFrameHeaderSize + hdr.body_len, hdr, decoded) != 0) {
        return false;
    }
    std::memcpy(body, decoded, hdr.body_len);
    body_len = hdr.body_len;
    return true;
}

void test_thread_push_and_seq()
{
    FramePublisher<SpscPublisher, SpscSubscriber> pub;
    Timing timing;
    assert(pub.create_or_recover(kCapacity, "gw-frame-pub-thread", MemoryType::Thread, timing) == 0);

    SpscSubscriber sub;
    assert(sub.subscribe(pub.shm()) == channel_status::kOk);

    const uint32_t first_body = 0x11223344;
    const uint32_t second_body = 0x55667788;
    assert(pub.push(static_cast<uint16_t>(MsgType::kChildOrder), kSrcGateway, &first_body, sizeof(first_body)) == 0);
    assert(pub.push(static_cast<uint16_t>(MsgType::kExecReport), kSrcGateway, &second_body, sizeof(second_body)) == 0);
    assert(pub.last_seq() == 2);

    const uint16_t expected_types[2] = {static_cast<uint16_t>(MsgType::kChildOrder),
                                        static_cast<uint16_t>(MsgType::kExecReport)};
    const uint32_t expected_bodies[2] = {first_body, second_body};
    char body[lumin::gw::kMaxFrameBody];
    MsgHeader hdr{};
    uint16_t body_len = 0;
    uint64_t last_seq = 0;
    for (int i = 0; i < 2; ++i) {
        assert(pop_and_decode(sub, hdr, body, body_len));
        assert(hdr.msg_type == expected_types[i]);
        assert(hdr.src_id == kSrcGateway);
        assert(lumin::wire::seq_gap(last_seq, hdr.seq) == 0);
        last_seq = hdr.seq;
        assert(body_len == sizeof(uint32_t));
        assert(std::memcmp(body, &expected_bodies[i], sizeof(uint32_t)) == 0);
    }
}

void test_heartbeat_due_with_injected_clock()
{
    FramePublisher<SpscPublisher, SpscSubscriber> pub;
    Timing timing;
    timing.heartbeat_ms = 1000;
    assert(pub.create_or_recover(kCapacity, "gw-frame-pub-heartbeat", MemoryType::Thread, timing) == 0);

    SpscSubscriber sub;
    assert(sub.subscribe(pub.shm()) == channel_status::kOk);

    constexpr uint64_t kMs = 1'000'000ULL;
    assert(pub.send_heartbeat_if_due(1000 * kMs) == 0);  // 首次:now - 0 >= 间隔

    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(hdr.src_id == kSrcGateway);
    assert(hdr.seq == 1);
    assert(body_len == sizeof(lumin::wire::HeartbeatBody));
    lumin::wire::HeartbeatBody heartbeat{};
    std::memcpy(&heartbeat, body, sizeof(heartbeat));
    assert(heartbeat.boot_id == pub.boot_id());
    assert(heartbeat.reserved == 0);

    // 间隔内:不产生帧
    assert(pub.send_heartbeat_if_due(1010 * kMs) == 0);
    char scratch[lumin::wire::kFrameHeaderSize];
    assert(sub.try_pop(scratch, static_cast<int>(sizeof(scratch))) == channel_status::kWouldBlock);

    // 到期:seq 继续递增
    assert(pub.send_heartbeat_if_due(2001 * kMs) == 0);
    assert(pop_and_decode(sub, hdr, body, body_len));
    assert(hdr.seq == 2);
}

void test_congestion_timeout()
{
    FramePublisher<SpscPublisher, SpscSubscriber> pub;
    Timing timing;
    timing.push_timeout_ms = 2;
    assert(pub.create_or_recover(4096, "gw-frame-pub-congestion", MemoryType::Thread, timing) == 0);

    // 帧长 56B(40+16),无消费者时写满 4096B 后下一次 push 必须超时。
    // 计划原文「push 超大小帧」不可构造:encode_frame 上界是 40+kMaxFrameBody,
    // 单帧永远小于 4096,故改为写满触发同一条 kWouldBlock→timeout 路径。
    uint8_t body[16]{};
    int result = 0;
    int sent = 0;
    for (; sent < 200; ++sent) {
        result = pub.push(static_cast<uint16_t>(MsgType::kHeartbeat), kSrcGateway, body, sizeof(body));
        if (result != 0) {
            break;
        }
    }
    assert(result == lumin::comm::kErrChannelTimeout);
    assert(pub.congestion_count() > 0);
    assert(pub.last_seq() == static_cast<uint64_t>(sent));  // 失败帧不推进 seq
}

void test_heartbeat_ignores_stale_now()
{
    FramePublisher<SpscPublisher, SpscSubscriber> pub;
    Timing timing;
    timing.heartbeat_ms = 1000;
    assert(pub.create_or_recover(kCapacity, "gw-frame-pub-stale-now", MemoryType::Thread, timing) == 0);

    SpscSubscriber sub;
    assert(sub.subscribe(pub.shm()) == channel_status::kOk);

    // App::step 的 now 在进入本轮前取得,而本轮 push 用 get_ns_monotonic()
    // 刷新 last_frame_mono —— now 可能早于 last。无符号相减会回绕成极大值,
    // 误判「到期」导致每轮都发心跳;这里锁住该边界。
    const uint64_t now_captured = get_ns_monotonic();
    const uint32_t body = 0x11223344;
    assert(pub.push(static_cast<uint16_t>(MsgType::kChildOrder), kSrcGateway, &body, sizeof(body)) == 0);

    MsgHeader hdr{};
    char decoded[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(sub, hdr, decoded, body_len));

    assert(pub.send_heartbeat_if_due(now_captured) == 0);
    char scratch[lumin::wire::kFrameHeaderSize];
    assert(sub.try_pop(scratch, static_cast<int>(sizeof(scratch))) == channel_status::kWouldBlock);
}

std::string unique_topic(const char* base)
{
    return std::string(base) + "-" + std::to_string(::getpid());
}

std::string shared_path(const std::string& topic)
{
    return std::string(DEFAULT_SHARED_MEMORY_PREFIX) + "/" + topic;
}

void test_shared_live_channel_rejected()
{
    const std::string topic = unique_topic("gw-frame-pub-live");
    ::unlink(shared_path(topic).c_str());
    {
        FramePublisher<Pulisher, Subscriber> live;
        Timing live_timing;
        live_timing.heartbeat_ms = 5;
        assert(live.create_or_recover(kCapacity, topic, MemoryType::Shared, live_timing) == 0);

        std::atomic<bool> stop{false};
        std::thread beat([&live, &stop] {
            while (!stop.load(std::memory_order_relaxed)) {
                live.send_heartbeat_if_due(get_ns_monotonic());
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });

        FramePublisher<Pulisher, Subscriber> contender;
        Timing probe_timing;
        probe_timing.probe_silence_ms = 200;
        const int result = contender.create_or_recover(kCapacity, topic, MemoryType::Shared, probe_timing);

        stop.store(true, std::memory_order_relaxed);
        beat.join();
        assert(result == lumin::comm::kErrChannelUnavailable);
    }
    ::unlink(shared_path(topic).c_str());
}

void test_shared_stale_channel_recovered()
{
    const std::string topic = unique_topic("gw-frame-pub-stale");
    ::unlink(shared_path(topic).c_str());
    {
        FramePublisher<Pulisher, Subscriber> stale;
        Timing timing;
        assert(stale.create_or_recover(kCapacity, topic, MemoryType::Shared, timing) == 0);
        // 故意不推任何帧:模拟生产者崩溃后残留的 shm。

        FramePublisher<Pulisher, Subscriber> reborn;
        Timing probe_timing;
        probe_timing.probe_silence_ms = 50;
        assert(reborn.create_or_recover(kCapacity, topic, MemoryType::Shared, probe_timing) == 0);
    }
    ::unlink(shared_path(topic).c_str());
}

void test_probe_attach_failure_refuses_startup()
{
    const std::string topic = unique_topic("gw-frame-pub-noprobe");
    ::unlink(shared_path(topic).c_str());
    {
        Pulisher live;
        assert(live.create(kCapacity, topic, MemoryType::Shared) == channel_status::kOk);

        // 占满全部订阅槽:探测者无法 attach。此时「探测不到」不等于「陈旧」——
        // 活通道可能只是没有空槽,必须 fail closed 拒绝启动,不得 unlink 覆盖。
        Subscriber holders[MAX_SUBCRIBE_NUM];
        for (auto& holder : holders) {
            assert(holder.subscribe(topic) == channel_status::kOk);
        }

        FramePublisher<Pulisher, Subscriber> contender;
        Timing timing;
        timing.probe_silence_ms = 50;
        assert(contender.create_or_recover(kCapacity, topic, MemoryType::Shared, timing) ==
               lumin::comm::kErrChannelUnavailable);
    }
    ::unlink(shared_path(topic).c_str());
}

}  // namespace

int main()
{
    test_thread_push_and_seq();
    test_heartbeat_due_with_injected_clock();
    test_heartbeat_ignores_stale_now();
    test_congestion_timeout();
    test_shared_live_channel_rejected();
    test_shared_stale_channel_recovered();
    test_probe_attach_failure_refuses_startup();
    return 0;
}
