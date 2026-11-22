// trade_gw_app 集成测试(计划 Task 4 / 锚 §2.2·§2.5):
// 1) 投影链路:引擎 0x0105(src=1, seq=7) → step → fanout 收回同体、src_id=1、
//    seq 为 fanout 自身计数 1(帧头 seq 重编);
// 2) 引擎 boot:heartbeat A 建立、B 变化 → reports/fanout 各收 RESYNC 对;
//    fanout 在标记之间重放缓存的母单快照,END.record_count 为实际记录数;
// 3) md.snapshot(pop-lock)帧只计数不投影;
// 4) 心跳到期:两个生产通道各出一帧 0x0001。

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <thread>

// byte_channel 只读依赖的 -Wsign-compare 告警圈定在 include 处(同 Task 2/3)。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/topics.h"
#include "gateway/trade_gateway/reservation_ledger.h"
#include "gateway/trade_gateway/trade_gw_app.h"

namespace {

using lumin::comm::kSrcEngine;
using lumin::comm::kSrcGateway;
using lumin::comm::kSrcMdGateway;
using lumin::comm::kSrcT0;
using lumin::comm::MsgType;
using lumin::gw::TradeGwApp;
using lumin::gw::TradeGwConfig;
using lumin::wire::MsgHeader;

constexpr int kCapacity = 1 << 16;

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

// 两段式取帧 + decode(与 Task 3 测试同一口径)。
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

void test_fanout_projection_and_resync()
{
    SpscPublisher engine_pub;
    assert(engine_pub.create(kCapacity, "gw-trade-app-engine", MemoryType::Thread) == channel_status::kOk);
    Pulisher md_pub;
    assert(md_pub.create(kCapacity, "gw-trade-app-md", MemoryType::Thread) == channel_status::kOk);

    TradeGwApp app;
    app.attach_engine(engine_pub.shared_memory());
    app.attach_md(md_pub.shared_memory());
    TradeGwConfig cfg;
    cfg.type = MemoryType::Thread;
    assert(app.init(cfg) == 0);

    SpscSubscriber reports_sub;
    assert(reports_sub.subscribe(app.reports_shm()) == channel_status::kOk);
    Subscriber fanout_sub;
    assert(fanout_sub.subscribe(app.fanout_shm()) == channel_status::kOk);

    // --- ① 投影:引擎帧 seq=7,fanout 侧重编为自身 seq=1 ---
    lumin::wire::ParentStateMsg parent{};
    parent.parent_id = 100;
    parent.state = 3;
    parent.filled_qty = 500;
    parent.avg_fill_price = 1234000;
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcEngine, 7, &parent, sizeof(parent));
    assert(app.step(get_ns_monotonic()) == 0);

    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kParentState));
    assert(hdr.src_id == kSrcEngine);
    assert(hdr.seq == 1);  // fanout 自身计数,不是引擎的 7
    assert(body_len == sizeof(parent));
    assert(std::memcmp(body, &parent, sizeof(parent)) == 0);

    // T0 uses its own source id even though it shares the 0x0107 payload
    // family. The source must survive both the live projection and RESYNC
    // replay so query consumers can distinguish engine and T0 snapshots.
    lumin::wire::T0EventMsg t0{};
    t0.instance_id = 200;
    t0.evt = 2;
    t0.ts_ns = 123;
    t0.direction = 1;
    t0.confidence_ppm = 800000;
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kT0Event), kSrcT0, 8, &t0, sizeof(t0));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kT0Event));
    assert(hdr.src_id == kSrcT0);
    assert(body_len == sizeof(t0));
    assert(std::memcmp(body, &t0, sizeof(t0)) == 0);

    // 首个 step:fanout 已被投影帧刷新,不再补心跳;reports 尚未发过帧
    // (last_frame_mono=0),按契约立即发一次启动心跳。先排空,后续 step
    // 才能用「通道为空」判断没有新帧。
    char scratch[lumin::wire::kFrameHeaderSize];
    assert(fanout_sub.try_pop(scratch, static_cast<int>(sizeof(scratch))) == channel_status::kWouldBlock);
    assert(pop_and_decode(reports_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(hdr.src_id == kSrcGateway);
    assert(reports_sub.try_pop(scratch, static_cast<int>(sizeof(scratch))) == channel_status::kWouldBlock);

    // --- ② 引擎 boot A 建立,不触发 RESYNC ---
    const lumin::wire::HeartbeatBody boot_a{0xAAAA, 0};
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, 9, &boot_a, sizeof(boot_a));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.engine_boot_id() == 0xAAAA);
    assert(!app.engine_boot_changed());
    assert(!pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(!pop_and_decode(reports_sub, hdr, body, body_len));

    // --- ② 引擎 boot B 变化 → RESYNC 对 ---
    const lumin::wire::HeartbeatBody boot_b{0xBBBB, 0};
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcEngine, 10, &boot_b, sizeof(boot_b));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.engine_boot_id() == 0xBBBB);
    assert(app.engine_boot_changed());

    lumin::wire::ResyncMark mark{};
    // reports 只重放引擎可消费的回报/预占记录,当前缓存为空。
    for (int i = 0; i < 2; ++i) {
        assert(pop_and_decode(reports_sub, hdr, body, body_len));
        assert(hdr.src_id == kSrcGateway);
        assert(hdr.msg_type == static_cast<uint16_t>(i == 0 ? MsgType::kResyncBegin : MsgType::kResyncEnd));
        assert(body_len == sizeof(mark));
        std::memcpy(&mark, body, sizeof(mark));
        assert(mark.boot_id == 0xBBBB);
        assert(mark.record_count == 0);
    }
    // fanout 重放最新 ParentState/T0Event:BEGIN → snapshots → END。
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.src_id == kSrcGateway);
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kResyncBegin));
    std::memcpy(&mark, body, sizeof(mark));
    assert(mark.boot_id == 0xBBBB && mark.record_count == 0);
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.src_id == kSrcEngine);
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kParentState));
    assert(body_len == sizeof(parent));
    assert(std::memcmp(body, &parent, sizeof(parent)) == 0);
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.src_id == kSrcT0);
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kT0Event));
    assert(body_len == sizeof(t0));
    assert(std::memcmp(body, &t0, sizeof(t0)) == 0);
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.src_id == kSrcGateway);
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kResyncEnd));
    std::memcpy(&mark, body, sizeof(mark));
    assert(mark.boot_id == 0xBBBB && mark.record_count == 2);

    // --- ③ md.snapshot 只计数,不投影 ---
    uint8_t md_body[16]{};
    push_frame(md_pub, static_cast<uint16_t>(MsgType::kMdL1Snapshot), kSrcMdGateway, 1, md_body, sizeof(md_body));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.md_frame_count() == 1);
    assert(!pop_and_decode(fanout_sub, hdr, body, body_len));

    // --- ④ 心跳到期:两个生产通道各一帧 0x0001 ---
    const uint64_t due_now = get_ns_monotonic() + 2'000'000'000ULL;
    assert(app.step(due_now) == 0);

    assert(pop_and_decode(reports_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(hdr.src_id == kSrcGateway);
    assert(hdr.seq == 4);  // reports: 启动心跳 1 → RESYNC 2/3 → 到期心跳 4

    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kHeartbeat));
    assert(hdr.src_id == kSrcGateway);
    assert(hdr.seq == 7);  // 投影 1/2 → RESYNC_BEGIN/快照/END 3..6 → 到期心跳 7
}

void test_external_report_bridge()
{
    SpscPublisher engine_pub;
    assert(engine_pub.create(kCapacity, "gw-trade-app-external-engine", MemoryType::Thread) == channel_status::kOk);
    Pulisher md_pub;
    assert(md_pub.create(kCapacity, "gw-trade-app-external-md", MemoryType::Thread) == channel_status::kOk);

    TradeGwApp app;
    app.attach_engine(engine_pub.shared_memory());
    app.attach_md(md_pub.shared_memory());
    TradeGwConfig cfg;
    cfg.type = MemoryType::Thread;
    assert(app.init(cfg) == 0);

    SpscSubscriber reports_sub;
    assert(reports_sub.subscribe(app.reports_shm()) == channel_status::kOk);
    Subscriber fanout_sub;
    assert(fanout_sub.subscribe(app.fanout_shm()) == channel_status::kOk);

    lumin::wire::ExecutionReport report{};
    report.client_order_id = 9;
    report.cl_ord_id = 9;
    report.report_seq = 1;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kAck);
    report.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    report.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    report.qty = 100;
    assert(app.enqueue_external_report(report) == 0);
    assert(app.step(get_ns_monotonic()) == 0);

    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(reports_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kExecReport));
    assert(body_len == sizeof(report));
    assert(std::memcmp(body, &report, sizeof(report)) == 0);
    assert(pop_and_decode(fanout_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kExecReport));
    assert(body_len == sizeof(report));
    assert(std::memcmp(body, &report, sizeof(report)) == 0);
}

void test_entity_control_queue_publishes_on_step_thread()
{
    SpscPublisher engine_pub;
    assert(engine_pub.create(kCapacity, "gw-trade-app-control-engine", MemoryType::Thread) == channel_status::kOk);
    Pulisher md_pub;
    assert(md_pub.create(kCapacity, "gw-trade-app-control-md", MemoryType::Thread) == channel_status::kOk);

    TradeGwApp app;
    app.attach_engine(engine_pub.shared_memory());
    app.attach_md(md_pub.shared_memory());
    TradeGwConfig cfg;
    cfg.type = MemoryType::Thread;
    assert(app.init(cfg) == 0);
    SpscSubscriber reports_sub;
    assert(reports_sub.subscribe(app.reports_shm()) == channel_status::kOk);

    lumin::wire::EntityCtrl control{};
    control.ctrl_id = 11;
    control.entity_id = 22;
    control.entity = 1;
    control.action = 1;
    control.total_qty = 100;
    std::strncpy(control.symbol, "600519", sizeof(control.symbol) - 1);
    assert(app.enqueue_entity_control(control) == 0);
    assert(app.step(get_ns_monotonic()) == 0);

    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(reports_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kEntityCtrl));
    assert(body_len == sizeof(control));
    assert(std::memcmp(body, &control, sizeof(control)) == 0);
}

void test_reservation_request_is_accounted_and_published()
{
    SpscPublisher engine_pub;
    assert(engine_pub.create(kCapacity, "gw-trade-app-reservation-engine", MemoryType::Thread) == channel_status::kOk);
    Pulisher md_pub;
    assert(md_pub.create(kCapacity, "gw-trade-app-reservation-md", MemoryType::Thread) == channel_status::kOk);

    TradeGwApp app;
    app.attach_engine(engine_pub.shared_memory());
    app.attach_md(md_pub.shared_memory());
    TradeGwConfig cfg;
    cfg.type = MemoryType::Thread;
    assert(app.init(cfg) == 0);
    lumin::gw::ReservationLedger ledger;
    ledger.set_limits(88, 1, {1'000'000, 0});
    app.set_reservation_handler([&ledger](const lumin::wire::ResvRequest& request,
                                          lumin::wire::ResvEvent& event) {
        return ledger.apply(request, event);
    });
    SpscSubscriber reports_sub;
    assert(reports_sub.subscribe(app.reports_shm()) == channel_status::kOk);

    assert(app.step(get_ns_monotonic()) == 0);
    MsgHeader hdr{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    assert(pop_and_decode(reports_sub, hdr, body, body_len));  // startup heartbeat

    lumin::wire::ResvRequest request{};
    request.parent_id = 88;
    request.request_id = 1;
    request.kind = 1;
    request.op = 1;
    request.reason = 1;
    request.amount = 800'000;
    push_frame(engine_pub, static_cast<uint16_t>(MsgType::kResvRequest), kSrcEngine, 1, &request, sizeof(request));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.reservation_event_count() == 1);
    assert(pop_and_decode(reports_sub, hdr, body, body_len));
    assert(hdr.msg_type == static_cast<uint16_t>(MsgType::kResvEvent));
    assert(body_len == sizeof(lumin::wire::ResvEvent));
    lumin::wire::ResvEvent event{};
    std::memcpy(&event, body, sizeof(event));
    assert(event.parent_id == 88 && event.request_id == 1 && event.err_code == 0);
    assert(event.balance == 800'000);
}

}  // namespace

int main()
{
    test_fanout_projection_and_resync();
    test_external_report_bridge();
    test_entity_control_queue_publishes_on_step_thread();
    test_reservation_request_is_accounted_and_published();
    return 0;
}
