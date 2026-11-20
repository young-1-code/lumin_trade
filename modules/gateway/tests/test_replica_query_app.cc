// query_gateway 副本/App 集成测试(计划 Task 5 / 锚 §2.5 恢复、裁决 5):
// 1) 0x0105 两条母单/0x0106 进度/0x0201 成交进入副本,字段逐字节相等;
// 2) RESYNC_BEGIN(0x0206) 清空副本并置 resyncing;RESYNC_END(0x0207) 收尾;
// 3) fanout 的 trade_gateway boot 变化 → 重订阅 + 副本清空,重订阅后可继续收帧;
// 4) 成交队列上限 1024,超出丢最旧并计数。

#include <cassert>
#include <cstdint>
#include <cstring>

// byte_channel 只读依赖的 -Wsign-compare 告警圈定在 include 处。
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/common/topics.h"
#include "gateway/query_gateway/query_gw_app.h"
#include "gateway/query_gateway/replica_store.h"

namespace {

using lumin::comm::kSrcGateway;
using lumin::comm::MsgType;
using lumin::gw::QueryGwApp;
using lumin::gw::QueryGwConfig;
using lumin::gw::ReplicaStore;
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

void test_replica_fill_cap()
{
    ReplicaStore store;
    lumin::wire::ExecutionReport report{};
    const MsgHeader hdr = lumin::wire::make_header(MsgType::kExecReport, sizeof(report), kSrcGateway, 1);

    for (int i = 0; i < 1026; ++i) {
        report.report_seq = static_cast<uint64_t>(i);
        assert(store.on_frame(hdr, &report) == 0);
    }
    // Replaying a report sequence must not create a second read-side fill.
    assert(store.on_frame(hdr, &report) == 0);
    assert(store.fill_count() == 1024);
    assert(store.dropped_fills() == 2);
    assert(store.fill_at(0)->report_seq == 2);
    assert(store.fill_at(1023)->report_seq == 1025);
}

void test_replica_and_resync()
{
    Pulisher fanout_pub;
    assert(fanout_pub.create(kCapacity, "gw-query-app-fanout", MemoryType::Thread) == channel_status::kOk);

    QueryGwApp app;
    app.attach_fanout(fanout_pub.shared_memory());
    QueryGwConfig cfg;
    cfg.type = MemoryType::Thread;
    assert(app.init(cfg) == 0);

    // --- ① 副本:两条母单 + CtrlAck + 进度 + 成交 ---
    lumin::wire::ParentStateMsg parent_a{};
    parent_a.parent_id = 100;
    parent_a.state = 2;
    parent_a.filled_qty = 1000;
    parent_a.avg_fill_price = 1234000;
    lumin::wire::ParentStateMsg parent_b{};
    parent_b.parent_id = 200;
    parent_b.state = 4;
    parent_b.filled_qty = 500;
    lumin::wire::ProgressSnapshotMsg progress{};
    progress.parent_id = 100;
    progress.target_qty = 10000;
    progress.filled_qty = 1000;
    progress.progress_ppm = 100000;
    lumin::wire::CtrlAck ctrl_ack{};
    ctrl_ack.ctrl_id = 41;
    ctrl_ack.entity_id = 100;
    ctrl_ack.accepted = 0;
    ctrl_ack.err_code = 40003;
    lumin::wire::ExecutionReport fill{};
    fill.client_order_id = 9001;
    fill.cl_ord_id = 77;
    fill.parent_id = 100;
    fill.acct_id = 7;
    fill.report_seq = 3;
    fill.filled_qty = 1000;
    lumin::wire::ResvEvent reservation{};
    reservation.parent_id = 100;
    reservation.kind = 1;
    reservation.evt = 1;
    reservation.delta = 500000;
    reservation.balance = 500000;
    reservation.request_id = 77;

    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcGateway, 1, &parent_a, sizeof(parent_a));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcGateway, 2, &parent_b, sizeof(parent_b));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kProgressSnapshot), kSrcGateway, 3, &progress,
               sizeof(progress));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kCtrlAck), kSrcGateway, 4, &ctrl_ack, sizeof(ctrl_ack));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kExecReport), kSrcGateway, 5, &fill, sizeof(fill));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kResvEvent), kSrcGateway, 6, &reservation,
               sizeof(reservation));
    assert(app.step(get_ns_monotonic()) == 0);

    const ReplicaStore& replica = app.replica();
    assert(replica.parent_state(100) != nullptr);
    assert(std::memcmp(replica.parent_state(100), &parent_a, sizeof(parent_a)) == 0);
    assert(replica.parent_state(200) != nullptr);
    assert(std::memcmp(replica.parent_state(200), &parent_b, sizeof(parent_b)) == 0);
    assert(replica.progress(100) != nullptr);
    assert(std::memcmp(replica.progress(100), &progress, sizeof(progress)) == 0);
    const auto ctrl_acks = replica.ctrl_acks();
    assert(ctrl_acks.size() == 1);
    assert(std::memcmp(&ctrl_acks[0], &ctrl_ack, sizeof(ctrl_ack)) == 0);
    assert(replica.fill_count() == 1);
    assert(std::memcmp(replica.fill_at(0), &fill, sizeof(fill)) == 0);
    assert(replica.reservation(100, 1) != nullptr);
    assert(std::memcmp(replica.reservation(100, 1), &reservation, sizeof(reservation)) == 0);
    assert(replica.reservation_events().size() == 1);
    assert(!replica.resyncing());

    const auto report_snapshot = app.reports_snapshot();
    assert(report_snapshot.reports.size() == 1);
    assert(std::memcmp(&report_snapshot.reports[0], &fill, sizeof(fill)) == 0);
    const auto initial_report_epoch = report_snapshot.epoch;
    const auto filtered_snapshot = app.reports_snapshot(999);
    assert(filtered_snapshot.reports.empty());
    const auto account_snapshot = app.reports_snapshot(7);
    assert(account_snapshot.reports.size() == 1);
    assert(account_snapshot.parent_states.size() == 1);
    assert(account_snapshot.parent_states[0].parent_id == 100);
    assert(account_snapshot.progress_snapshots.size() == 1);
    assert(account_snapshot.ctrl_acks.size() == 1);
    assert(account_snapshot.reservation_events.size() == 1);

    // T0 keeps the newest point-in-time projection per instance while the
    // report snapshot retains distinct signal/exposure events for streaming.
    lumin::wire::T0EventMsg t0_signal{};
    t0_signal.instance_id = 500;
    t0_signal.evt = 2;
    t0_signal.ts_ns = 200;
    t0_signal.signal_id[0] = 1;
    t0_signal.confidence_ppm = 800000;
    lumin::wire::T0EventMsg t0_exposure{};
    t0_exposure.instance_id = 500;
    t0_exposure.evt = 3;
    t0_exposure.ts_ns = 300;
    t0_exposure.deviation_qty = 25;
    lumin::wire::T0EventMsg t0_late_signal = t0_signal;
    t0_late_signal.ts_ns = 250;
    t0_late_signal.signal_id[0] = 2;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kT0Event), kSrcGateway, 7,
               &t0_signal, sizeof(t0_signal));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kT0Event), kSrcGateway, 8,
               &t0_exposure, sizeof(t0_exposure));
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kT0Event), kSrcGateway, 9,
               &t0_late_signal, sizeof(t0_late_signal));
    // An exact replay is deduplicated but does not remove either event kind.
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kT0Event), kSrcGateway, 10,
               &t0_exposure, sizeof(t0_exposure));
    assert(app.step(get_ns_monotonic()) == 0);
    const auto* latest_t0 = replica.t0_event(500);
    assert(latest_t0 != nullptr);
    assert(latest_t0->evt == 3);
    assert(latest_t0->deviation_qty == 25);
    const auto t0_events = replica.t0_events();
    assert(t0_events.size() == 3);
    const auto t0_snapshot = app.reports_snapshot();
    assert(t0_snapshot.t0_events.size() == 3);

    // --- ② RESYNC_BEGIN 先清空,再等待记录;END 收尾 ---
    lumin::wire::ResyncMark begin{};
    begin.boot_id = 0xAAAA;
    begin.record_count = 0;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kResyncBegin), kSrcGateway, 5, &begin, sizeof(begin));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(replica.resyncing());
    assert(replica.parent_state(100) == nullptr);
    assert(replica.progress(100) == nullptr);
    assert(replica.fill_count() == 0);
    assert(replica.reservation(100, 1) == nullptr);
    assert(app.reports_snapshot().epoch > initial_report_epoch);

    lumin::wire::ResyncMark end{};
    end.boot_id = 0xAAAA;
    end.record_count = 2;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kResyncEnd), kSrcGateway, 6, &end, sizeof(end));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(!replica.resyncing());
    assert(replica.last_resync_count() == 2);

    // A RESYNC can happen without a trade_gateway boot change. Report
    // sequence numbers may restart from one in the new projection, so the
    // stream epoch must distinguish it from the previous cursor.
    fill.report_seq = 1;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kExecReport), kSrcGateway, 7,
               &fill, sizeof(fill));
    assert(app.step(get_ns_monotonic()) == 0);
    const auto resynced_snapshot = app.reports_snapshot();
    assert(resynced_snapshot.epoch > initial_report_epoch);
    assert(resynced_snapshot.reports.size() == 1);
    assert(resynced_snapshot.reports[0].report_seq == 1);

    // --- ③ trade_gateway boot 变化:清副本 + 重订阅,之后仍能收帧 ---
    lumin::wire::ParentStateMsg parent_c{};
    parent_c.parent_id = 300;
    parent_c.state = 2;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcGateway, 7, &parent_c, sizeof(parent_c));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(replica.parent_state(300) != nullptr);

    const lumin::wire::HeartbeatBody boot_a{0xAAAA, 0};
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcGateway, 8, &boot_a, sizeof(boot_a));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.trade_boot_id() == 0xAAAA);
    assert(replica.parent_state(300) != nullptr);  // 首次建立 boot 不算变化

    const lumin::wire::HeartbeatBody boot_b{0xBBBB, 0};
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kHeartbeat), kSrcGateway, 9, &boot_b, sizeof(boot_b));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.trade_boot_id() == 0xBBBB);
    assert(replica.parent_state(300) == nullptr);  // 重订阅时先清副本
    assert(!replica.resyncing());

    lumin::wire::ParentStateMsg parent_d{};
    parent_d.parent_id = 400;
    parent_d.state = 2;
    push_frame(fanout_pub, static_cast<uint16_t>(MsgType::kParentState), kSrcGateway, 10, &parent_d, sizeof(parent_d));
    assert(app.step(get_ns_monotonic()) == 0);
    assert(replica.parent_state(400) != nullptr);  // 重订阅后可继续收帧
}

}  // namespace

int main()
{
    test_replica_fill_cap();
    test_replica_and_resync();
    return 0;
}
