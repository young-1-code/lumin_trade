// 双进程端到端集成(计划 Task 7 / 框架 V1.3 §1.1、锚 §2.5):
// 引擎(SpscPublisher) → trade_gateway →(reports / fanout)→ query_gateway
// 副本,Thread 模式全链路。场景:
// 1) 投影链路:heartbeat(boot A)/0x0105/0x0106 → 双 App 交替 step →
//    query 副本字段与引擎原帧逐字节一致;reports 侧收到 trade 心跳;
// 2) seq/src_id 语义:fanout seq 连续,引擎投影 src=1,网关自产 src=0;
// 3) 引擎重启:heartbeat(boot B) → reports/fanout 各收 RESYNC 对 →
//    query 副本清空且 resyncing 归 false;
// 4) 静默告警:停止驱动并 sleep 过阈值 → md_silent()/silent() 为 true;
// 5) Shared 订阅等待生产者:fanout 尚不存在时 subscribe_retry 阻塞,
//    生产者出现后收到首帧。

#include <unistd.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

// byte_channel 只读依赖的 -Wsign-compare 告警圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/frame_publisher.h"
#include "gateway/common/topics.h"
#include "gateway/query_gateway/query_gw_app.h"
#include "gateway/trade_gateway/trade_gw_app.h"

namespace {

using lumin::comm::kSrcEngine;
using lumin::comm::kSrcGateway;
using lumin::comm::MsgType;
using lumin::gw::QueryGwApp;
using lumin::gw::QueryGwConfig;
using lumin::gw::TradeGwApp;
using lumin::gw::TradeGwConfig;
using lumin::wire::MsgHeader;

constexpr int kCapacity = 1 << 16;

struct Decoded {
    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody]{};
    uint16_t len = 0;
};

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

template <typename Sub>
bool pop_one(Sub& sub, Decoded& out)
{
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    if (sub.try_pop(frame, static_cast<int>(lumin::wire::kFrameHeaderSize)) != channel_status::kOk) {
        return false;
    }
    MsgHeader peek{};
    std::memcpy(&peek, frame, lumin::wire::kFrameHeaderSize);
    if (peek.body_len > lumin::gw::kMaxFrameBody) {
        return false;
    }
    if (peek.body_len > 0 && sub.try_pop(frame + lumin::wire::kFrameHeaderSize, peek.body_len) != channel_status::kOk) {
        return false;
    }
    const char* body = nullptr;
    if (lumin::wire::decode_frame(frame, lumin::wire::kFrameHeaderSize + peek.body_len, out.hdr, body) != 0) {
        return false;
    }
    std::memcpy(out.body, body, peek.body_len);
    out.len = peek.body_len;
    return true;
}

template <typename Sub>
std::vector<Decoded> drain(Sub& sub)
{
    std::vector<Decoded> frames;
    Decoded frame;
    while (pop_one(sub, frame)) {
        frames.push_back(frame);
    }
    return frames;
}

const Decoded* find_type(const std::vector<Decoded>& frames, uint16_t type)
{
    for (const Decoded& frame : frames) {
        if (frame.hdr.msg_type == type) {
            return &frame;
        }
    }
    return nullptr;
}

void assert_seq_continuous(const std::vector<Decoded>& frames)
{
    assert(!frames.empty());
    for (size_t i = 1; i < frames.size(); ++i) {
        assert(frames[i].hdr.seq == frames[i - 1].hdr.seq + 1);
    }
}

void test_e2e_projection_restart_and_silence()
{
    SpscPublisher engine_pub;
    assert(engine_pub.create(kCapacity, "gw-e2e-engine", MemoryType::Thread) == channel_status::kOk);
    Pulisher md_pub;
    assert(md_pub.create(kCapacity, "gw-e2e-md", MemoryType::Thread) == channel_status::kOk);

    TradeGwConfig trade_cfg;
    trade_cfg.type = MemoryType::Thread;
    trade_cfg.timing.heartbeat_ms = 50;
    trade_cfg.timing.silence_ms = 150;

    TradeGwApp trade;
    trade.attach_engine(engine_pub.shared_memory());
    trade.attach_md(md_pub.shared_memory());
    assert(trade.init(trade_cfg) == 0);

    // 两个 fanout 订阅者:trade 侧 spy 校验 seq/src_id,query 侧重建副本。
    Subscriber fanout_spy;
    assert(fanout_spy.subscribe(trade.fanout_shm()) == channel_status::kOk);
    QueryGwConfig query_cfg;
    query_cfg.type = MemoryType::Thread;
    query_cfg.timing.heartbeat_ms = 50;
    query_cfg.timing.silence_ms = 150;
    QueryGwApp query;
    query.attach_fanout(trade.fanout_shm());
    assert(query.init(query_cfg) == 0);

    // 模拟引擎回报接收端(single subscriber)。
    SpscSubscriber reports_sub;
    assert(reports_sub.subscribe(trade.reports_shm()) == channel_status::kOk);

    // --- ① 投影链路:heartbeat(boot A) → 母单 → 进度 ---
    const lumin::wire::HeartbeatBody boot_a{0xAAAA, 0};
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, 1, &boot_a, sizeof(boot_a));

    lumin::wire::ParentStateMsg parent{};
    parent.parent_id = 100;
    parent.state = 2;
    parent.filled_qty = 1000;
    parent.avg_fill_price = 1234000;
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcEngine, 2, &parent, sizeof(parent));

    lumin::wire::ProgressSnapshotMsg progress{};
    progress.parent_id = 100;
    progress.target_qty = 10000;
    progress.filled_qty = 1000;
    progress.progress_ppm = 100000;
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kProgressSnapshot), kSrcEngine, 3, &progress,
               sizeof(progress));

    const uint64_t now = get_ns_monotonic();
    assert(trade.step(now) == 0);
    assert(query.step(now) == 0);
    // 第二次交替用于确认查询侧已排空(投影/心跳同批到达时也不漏)。
    assert(trade.step(get_ns_monotonic()) == 0);
    assert(query.step(get_ns_monotonic()) == 0);

    assert(trade.engine_boot_id() == 0xAAAA);

    const lumin::gw::ReplicaStore& replica = query.replica();
    assert(replica.parent_state(100) != nullptr);
    assert(std::memcmp(replica.parent_state(100), &parent, sizeof(parent)) == 0);
    assert(replica.progress(100) != nullptr);
    assert(std::memcmp(replica.progress(100), &progress, sizeof(progress)) == 0);

    // --- ② fanout seq 连续 + src_id 语义 ---
    const std::vector<Decoded> fanout_frames = drain(fanout_spy);
    assert_seq_continuous(fanout_frames);
    assert(fanout_frames[0].hdr.msg_type == static_cast<uint16_t>(MsgType::kParentState));
    assert(fanout_frames[0].hdr.seq == 1);  // fanout 自身计数,不是引擎的 2
    assert(fanout_frames[0].hdr.src_id == kSrcEngine);
    assert(std::memcmp(fanout_frames[0].body, &parent, sizeof(parent)) == 0);
    const Decoded* projected_progress = find_type(fanout_frames, static_cast<uint16_t>(MsgType::kProgressSnapshot));
    assert(projected_progress != nullptr);
    assert(projected_progress->hdr.src_id == kSrcEngine);
    assert(std::memcmp(projected_progress->body, &progress, sizeof(progress)) == 0);
    for (const Decoded& frame : fanout_frames) {
        if (frame.hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat)) {
            assert(frame.hdr.src_id == kSrcGateway);  // 网关自产
        }
    }

    // reports 侧:trade 保活心跳(src=0)
    const std::vector<Decoded> reports_frames = drain(reports_sub);
    assert(!reports_frames.empty());
    assert_seq_continuous(reports_frames);
    const Decoded* reports_heartbeat = find_type(reports_frames, static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(reports_heartbeat != nullptr);
    assert(reports_heartbeat->hdr.src_id == kSrcGateway);

    // --- ③ 引擎重启:heartbeat(boot B) → RESYNC 对 ---
    const lumin::wire::HeartbeatBody boot_b{0xBBBB, 0};
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, 4, &boot_b, sizeof(boot_b));
    assert(trade.step(get_ns_monotonic()) == 0);
    assert(trade.engine_boot_id() == 0xBBBB);
    assert(query.step(get_ns_monotonic()) == 0);

    const std::vector<Decoded> resync_fanout = drain(fanout_spy);
    assert_seq_continuous(resync_fanout);
    const Decoded* begin = find_type(resync_fanout, static_cast<uint16_t>(MsgType::kResyncBegin));
    const Decoded* end = find_type(resync_fanout, static_cast<uint16_t>(MsgType::kResyncEnd));
    assert(begin != nullptr && end != nullptr);
    assert(begin->hdr.src_id == kSrcGateway);
    assert(end->hdr.src_id == kSrcGateway);
    lumin::wire::ResyncMark mark{};
    std::memcpy(&mark, begin->body, sizeof(mark));
    assert(mark.boot_id == 0xBBBB);
    std::memcpy(&mark, end->body, sizeof(mark));
    assert(mark.boot_id == 0xBBBB);
    assert(mark.record_count == 2);

    const std::vector<Decoded> resync_reports = drain(reports_sub);
    assert_seq_continuous(resync_reports);
    assert(find_type(resync_reports, static_cast<uint16_t>(MsgType::kResyncBegin)) != nullptr);
    assert(find_type(resync_reports, static_cast<uint16_t>(MsgType::kResyncEnd)) != nullptr);

    // query 副本先清空,再由 RESYNC 快照重建,END 收尾后可继续查询。
    assert(replica.parent_state(100) != nullptr);
    assert(std::memcmp(replica.parent_state(100), &parent, sizeof(parent)) == 0);
    assert(replica.progress(100) != nullptr);
    assert(std::memcmp(replica.progress(100), &progress, sizeof(progress)) == 0);
    assert(replica.fill_count() == 0);
    assert(!replica.resyncing());

    // --- ④ 静默告警:停止驱动并跨过 silence 阈值 ---
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    assert(trade.md_silent(get_ns_monotonic()));
    assert(query.silent(get_ns_monotonic()));
}

std::string shared_path(const std::string& topic)
{
    return lumin::gw::detail::shared_path_for_topic(topic);
}

void test_subscribe_waits_for_producer()
{
    const std::string suffix = "--e2e-" + std::to_string(::getpid());
    const std::string topic = std::string(lumin::gw::kTopicGwFanout) + suffix;
    ::unlink(shared_path(topic).c_str());

    QueryGwApp query;
    QueryGwConfig cfg;
    cfg.type = MemoryType::Shared;
    cfg.topic_suffix = suffix;
    cfg.timing.retry_ms = 20;
    cfg.timing.silence_ms = 150;

    std::atomic<bool> done{false};
    std::atomic<int> init_result{-1};
    std::thread init_thread([&query, &cfg, &done, &init_result] {
        init_result.store(query.init(cfg));
        done.store(true);
    });

    // 让 subscribe_retry 先进入等待,再创建 trade 侧 fanout 通道。
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    Pulisher trade_fanout;
    assert(trade_fanout.create(lumin::gw::kCapGwFanout, topic, MemoryType::Shared) == channel_status::kOk);

    for (int i = 0; i < 200 && !done.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    assert(done.load());
    init_thread.join();
    assert(init_result.load() == 0);

    lumin::wire::ParentStateMsg parent{};
    parent.parent_id = 100;
    parent.state = 2;
    push_frame(trade_fanout, static_cast<uint16_t>(MsgType::kParentState), kSrcGateway, 1, &parent, sizeof(parent));
    assert(query.step(get_ns_monotonic()) == 0);
    assert(query.replica().parent_state(100) != nullptr);
    assert(std::memcmp(query.replica().parent_state(100), &parent, sizeof(parent)) == 0);

    ::unlink(shared_path(topic).c_str());
}

}  // namespace

int main()
{
    test_e2e_projection_restart_and_silence();
    test_subscribe_waits_for_producer();
    return 0;
}
