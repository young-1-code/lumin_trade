// frame_subscriber 集成测试(计划 Task 3 / 锚 §2.2·§2.5):
// 1) Thread 模式三帧往返:heartbeat/ChildOrderMsg(96B)/ExecutionReport(124B)
//    的 msg_type/seq/body 逐字节还原;
// 2) seq 空洞:seq=1,2,5 → holes()==2;
// 3) boot 跟踪:heartbeat boot A→B,take_boot_changed 只报一次;
// 4) 致命帧:magic 破坏 → pop_frame 返回 kErrFrameCheck;
// 5) 静默告警:silence_ms 注入 50ms,无帧 60ms 后 silent()==true;
// 6) pop-lock 模式(md 通道口径)三帧往返相等;
// 7) Shared 订阅重试:topic 尚不存在时阻塞重试,生产者出现后取到首帧。

#include <unistd.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>

// byte_channel 只读依赖的 -Wsign-compare 告警圈定在 include 处(同 Task 2 口径)。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "gateway/common/topics.h"

namespace {

using lumin::comm::kSrcEngine;
using lumin::comm::MsgType;
using lumin::gw::Frame;
using lumin::gw::FrameSubscriber;
using lumin::gw::PopMode;
using lumin::gw::Timing;
using lumin::wire::MsgHeader;

constexpr int kCapacity = 1 << 16;

// 手工发帧:指定 seq(计划 ② 需要构造空洞),帧逻辑全部复用 comm::wire。
template <typename Pub>
void push_frame(Pub& pub, uint16_t msg_type, uint32_t src_id, uint64_t seq, const void* body, uint16_t body_len)
{
    MsgHeader hdr = lumin::wire::make_header(static_cast<MsgType>(msg_type), body_len, src_id, seq);
    lumin::wire::finalize_crc32(hdr, body);
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    size_t frame_len = 0;
    assert(lumin::wire::encode_frame(frame, sizeof(frame), hdr, body, &frame_len) == 0);
    assert(pub.try_push(frame, static_cast<int>(frame_len)) == channel_status::kOk);
}

template <typename Pub>
void push_heartbeat(uint64_t boot_id, uint64_t seq, Pub& pub)
{
    const lumin::wire::HeartbeatBody body{boot_id, 0};
    push_frame(pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, seq, &body, sizeof(body));
}

void test_three_frames_roundtrip()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-roundtrip", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    lumin::wire::HeartbeatBody heartbeat{0x1122334455667788ULL, 0};
    lumin::wire::ChildOrderMsg child{};
    child.client_order_id = 9001;
    child.price = 1234500;
    child.qty = 200;
    std::memcpy(child.symbol, "600000", 6);
    lumin::wire::ExecutionReport report{};
    report.client_order_id = 9001;
    report.report_seq = 7;
    report.price = 1234500;
    report.qty = 100;
    report.filled_qty = 100;

    push_frame(pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, 1, &heartbeat, sizeof(heartbeat));
    push_frame(pub, static_cast<uint16_t>(MsgType::kChildOrder), kSrcEngine, 2, &child, sizeof(child));
    push_frame(pub, static_cast<uint16_t>(MsgType::kExecReport), kSrcEngine, 3, &report, sizeof(report));

    Frame frame{};
    assert(sub.pop_frame(frame) == 0);
    assert(frame.hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(frame.hdr.src_id == kSrcEngine);
    assert(frame.hdr.seq == 1);
    assert(frame.body_len == sizeof(heartbeat));
    assert(std::memcmp(frame.body, &heartbeat, sizeof(heartbeat)) == 0);
    assert(sub.boot_id() == heartbeat.boot_id);

    assert(sub.pop_frame(frame) == 0);
    assert(frame.hdr.msg_type == static_cast<uint16_t>(MsgType::kChildOrder));
    assert(frame.hdr.seq == 2);
    assert(frame.body_len == sizeof(child));
    assert(std::memcmp(frame.body, &child, sizeof(child)) == 0);

    assert(sub.pop_frame(frame) == 0);
    assert(frame.hdr.msg_type == static_cast<uint16_t>(MsgType::kExecReport));
    assert(frame.hdr.seq == 3);
    assert(frame.body_len == sizeof(report));
    assert(std::memcmp(frame.body, &report, sizeof(report)) == 0);

    assert(sub.pop_frame(frame) == channel_status::kWouldBlock);
    assert(sub.holes() == 0);
}

void test_seq_holes()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-holes", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    push_heartbeat(1, 1, pub);
    push_heartbeat(1, 2, pub);
    push_heartbeat(1, 5, pub);

    Frame frame{};
    for (int i = 0; i < 3; ++i) {
        assert(sub.pop_frame(frame) == 0);
    }
    assert(sub.holes() == 2);  // 缺 seq 3、4
}

void test_boot_change_reported_once()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-boot", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    push_heartbeat(0xAAAA, 1, pub);
    Frame frame{};
    assert(sub.pop_frame(frame) == 0);
    assert(sub.boot_id() == 0xAAAA);
    assert(!sub.take_boot_changed());

    push_heartbeat(0xBBBB, 2, pub);
    assert(sub.pop_frame(frame) == 0);
    assert(sub.boot_id() == 0xBBBB);
    assert(sub.take_boot_changed());
    assert(!sub.take_boot_changed());
}

void test_corrupted_magic_is_fatal()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-corrupt", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    const lumin::wire::HeartbeatBody body{1, 0};
    MsgHeader hdr = lumin::wire::make_header(MsgType::kHeartbeat, sizeof(body), kSrcEngine, 1);
    lumin::wire::finalize_crc32(hdr, &body);
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    size_t frame_len = 0;
    assert(lumin::wire::encode_frame(frame, sizeof(frame), hdr, &body, &frame_len) == 0);
    frame[0] ^= 0xFF;  // 破坏 magic
    assert(pub.try_push(frame, static_cast<int>(frame_len)) == channel_status::kOk);

    Frame out{};
    assert(sub.pop_frame(out) == lumin::comm::kErrFrameCheck);
}

void test_silence_alarm()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-silence", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    timing.silence_ms = 50;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    assert(!sub.silent(get_ns_monotonic()));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    assert(sub.silent(get_ns_monotonic()));
}

void test_silence_ignores_stale_now()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-stale-now", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    timing.silence_ms = 50;
    assert(sub.attach(pub.shared_memory(), PopMode::kCopy, timing) == 0);

    // 调用方的 now 在取帧之前取得(step 入口口径):取帧刷新 last_frame 后,
    // 用旧 now 判定不得因无符号回绕误报静默。
    const uint64_t stale_now = get_ns_monotonic();
    push_heartbeat(1, 1, pub);
    Frame frame{};
    assert(sub.pop_frame(frame) == 0);
    assert(!sub.silent(stale_now));
}

void test_pop_lock_roundtrip()
{
    SpscPublisher pub;
    assert(pub.create(kCapacity, "gw-frame-sub-poplock", MemoryType::Thread) == channel_status::kOk);

    FrameSubscriber<SpscSubscriber> sub;
    Timing timing;
    assert(sub.attach(pub.shared_memory(), PopMode::kPopLock, timing) == 0);

    lumin::wire::ChildOrderMsg child{};
    child.client_order_id = 42;
    child.qty = 300;
    push_frame(pub, static_cast<uint16_t>(MsgType::kChildOrder), kSrcEngine, 1, &child, sizeof(child));

    Frame frame{};
    assert(sub.pop_frame(frame) == 0);
    assert(frame.hdr.seq == 1);
    assert(frame.body_len == sizeof(child));
    assert(std::memcmp(frame.body, &child, sizeof(child)) == 0);
}

std::string unique_topic(const char* base)
{
    return std::string(base) + "-" + std::to_string(::getpid());
}

std::string shared_path(const std::string& topic)
{
    return std::string(DEFAULT_SHARED_MEMORY_PREFIX) + "/" + topic;
}

void test_shared_subscribe_retry()
{
    const std::string topic = unique_topic("gw-frame-sub-retry");
    ::unlink(shared_path(topic).c_str());

    FrameSubscriber<Subscriber> sub;
    Timing timing;
    timing.retry_ms = 20;
    std::atomic<bool> subscribed{false};
    std::thread waiter([&sub, &subscribed, &topic, &timing] {
        assert(sub.subscribe_retry(topic, PopMode::kCopy, timing) == 0);
        subscribed.store(true, std::memory_order_release);
    });

    // 先让 subscribe_retry 进入重试循环,再创建生产者(锚 §2.5 重试直至出现)。
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Pulisher pub;
    assert(pub.create(kCapacity, topic, MemoryType::Shared) == channel_status::kOk);

    for (int i = 0; i < 200 && !subscribed.load(std::memory_order_acquire); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(subscribed.load(std::memory_order_acquire));
    waiter.join();

    push_heartbeat(0x1234, 1, pub);
    Frame frame{};
    assert(sub.pop_frame(frame) == 0);
    assert(frame.hdr.seq == 1);
    assert(sub.boot_id() == 0x1234);

    ::unlink(shared_path(topic).c_str());
}

}  // namespace

int main()
{
    test_three_frames_roundtrip();
    test_seq_holes();
    test_boot_change_reported_once();
    test_corrupted_magic_is_fatal();
    test_silence_alarm();
    test_silence_ignores_stale_now();
    test_pop_lock_roundtrip();
    test_shared_subscribe_retry();
    return 0;
}
