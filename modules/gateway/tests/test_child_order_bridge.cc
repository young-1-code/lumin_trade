#include <cassert>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/msg_header.h"
#include "gateway/trade_gateway/child_bridge.h"
#include "gateway/trade_gateway/trade_gw_app.h"
#include "trade_gateway/adapter/stock/stock.hpp"
#include "trade_gateway/core/account_manager.hpp"
#include "trade_gateway/core/core.hpp"
#include "trade_gateway/risk/risk.hpp"

namespace {

using lumin::comm::MsgType;
using lumin::wire::ExecutionReport;
using lumin::wire::MsgHeader;
using lumin::gw::TradeGwApp;
using lumin::gw::TradeGwConfig;

constexpr int kCapacity = 1 << 16;

template <typename Pub>
void push_frame(Pub& pub, uint16_t msg_type, const void* body, uint16_t body_len)
{
    MsgHeader header = lumin::wire::make_header(static_cast<MsgType>(msg_type), body_len, lumin::comm::kSrcEngine, 1);
    lumin::wire::finalize_crc32(header, body);
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    size_t frame_len = 0;
    assert(lumin::wire::encode_frame(frame, sizeof(frame), header, body, &frame_len) == 0);
    assert(pub.try_push(frame, static_cast<int>(frame_len)) == channel_status::kOk);
}

template <typename Sub>
bool pop_frame(Sub& sub, MsgHeader& header, char* body, uint16_t& body_len)
{
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody];
    if (sub.try_pop(frame, static_cast<int>(lumin::wire::kFrameHeaderSize)) != channel_status::kOk) return false;
    std::memcpy(&header, frame, lumin::wire::kFrameHeaderSize);
    if (header.body_len > lumin::gw::kMaxFrameBody) return false;
    if (header.body_len != 0 &&
        sub.try_pop(frame + lumin::wire::kFrameHeaderSize, header.body_len) != channel_status::kOk)
        return false;
    const char* decoded = nullptr;
    if (lumin::wire::decode_frame(frame, lumin::wire::kFrameHeaderSize + header.body_len, header, decoded) != 0)
        return false;
    if (header.body_len != 0) std::memcpy(body, decoded, header.body_len);
    body_len = header.body_len;
    return true;
}

std::vector<ExecutionReport> drain_reports(SpscSubscriber& subscriber)
{
    std::vector<ExecutionReport> result;
    MsgHeader header{};
    char body[lumin::gw::kMaxFrameBody];
    uint16_t body_len = 0;
    while (pop_frame(subscriber, header, body, body_len)) {
        if (header.msg_type != static_cast<uint16_t>(MsgType::kExecReport) || body_len != sizeof(ExecutionReport))
            continue;
        ExecutionReport report{};
        std::memcpy(&report, body, sizeof(report));
        result.push_back(report);
    }
    return result;
}

struct Harness {
    SpscPublisher engine;
    Pulisher md;
    TradeGwApp app;
    std::unique_ptr<lumin::trade_gateway::GatewayCore> core;
    std::unique_ptr<lumin::gw::ChildOrderBridge> bridge;
    SpscSubscriber reports;

    static int next_id()
    {
        static int id = 0;
        return ++id;
    }

    explicit Harness(std::shared_ptr<lumin::trade_gateway::AccountAdapterManager> manager,
                     std::shared_ptr<lumin::trade_gateway::IRiskChecker> risk =
                         std::make_shared<lumin::trade_gateway::BasicRiskChecker>(),
                     lumin::gw::ReservationLedger* reservations = nullptr)
    {
        const std::string suffix = std::to_string(next_id());
        assert(engine.create(kCapacity, "bridge-test-engine-" + suffix, MemoryType::Thread) == channel_status::kOk);
        assert(md.create(kCapacity, "bridge-test-md-" + suffix, MemoryType::Thread) == channel_status::kOk);
        app.attach_engine(engine.shared_memory());
        app.attach_md(md.shared_memory());
        TradeGwConfig config;
        config.type = MemoryType::Thread;
        assert(app.init(config) == 0);
        core = std::make_unique<lumin::trade_gateway::GatewayCore>(std::move(manager),
                                                                    std::make_shared<lumin::trade_gateway::MemoryStateStore>(),
                                                                    std::move(risk));
        core->start();
        bridge = std::make_unique<lumin::gw::ChildOrderBridge>(app, *core, reservations);
        app.set_child_order_handler([this](const lumin::wire::ChildOrderMsg& order) {
            return bridge->on_child_order(order);
        });
        app.set_child_cancel_handler([this](const lumin::wire::ChildCancelMsg& cancel) {
            return bridge->on_child_cancel(cancel);
        });
        assert(reports.subscribe(app.reports_shm()) == channel_status::kOk);
        assert(app.step(get_ns_monotonic()) == 0);
        (void)drain_reports(reports);  // startup heartbeat
    }

    std::vector<ExecutionReport> send(const lumin::wire::ChildOrderMsg& order)
    {
        push_frame(engine, static_cast<uint16_t>(MsgType::kChildOrder), &order, sizeof(order));
        assert(app.step(get_ns_monotonic()) == 0);
        // Child handlers enqueue reports from inside drain_engine; the next
        // step publishes that queue through both gateway output channels.
        assert(app.step(get_ns_monotonic()) == 0);
        return drain_reports(reports);
    }

    std::vector<ExecutionReport> cancel(const lumin::wire::ChildCancelMsg& cancel_request)
    {
        push_frame(engine, static_cast<uint16_t>(MsgType::kChildCancel), &cancel_request, sizeof(cancel_request));
        assert(app.step(get_ns_monotonic()) == 0);
        assert(app.step(get_ns_monotonic()) == 0);
        return drain_reports(reports);
    }
};

lumin::wire::ChildOrderMsg order(uint64_t client_order_id)
{
    lumin::wire::ChildOrderMsg result{};
    result.parent_id = 88;
    result.client_order_id = client_order_id;
    result.acct_id = 7;
    result.prod_id = 3;
    std::strncpy(result.symbol, "600000", sizeof(result.symbol) - 1);
    result.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    result.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    result.price = 100000;
    result.qty = 100;
    return result;
}

std::shared_ptr<lumin::trade_gateway::AccountAdapterManager> manager(
    lumin::trade_gateway::FakeStockRuntime::PlaceMode mode = lumin::trade_gateway::FakeStockRuntime::PlaceMode::kAck,
    bool cancel_rejected = false)
{
    auto runtime = std::make_shared<lumin::trade_gateway::FakeStockRuntime>();
    runtime->set_place_mode(mode);
    runtime->set_cancel_rejected(cancel_rejected);
    auto result = std::make_shared<lumin::trade_gateway::AccountAdapterManager>();
    assert(result->register_stock_runtime(lumin::trade_gateway::Vendor::kMock, runtime).ok());
    lumin::trade_gateway::AccountLoginRequest login;
    login.account = {lumin::trade_gateway::AssetClass::kStock, 7};
    login.vendor = lumin::trade_gateway::Vendor::kMock;
    login.sdk_version = "fake-mock-v1";
    login.stock.account = login.account;
    login.stock.user_id = "bridge-test";
    login.stock.password = "secret";
    assert(result->login(login).ok());
    return result;
}

void test_risk_reject_has_sequence()
{
    auto risk = std::make_shared<lumin::trade_gateway::BasicRiskChecker>();
    risk->set_kill_switch(true);
    Harness harness(manager(), risk);
    const auto reports = harness.send(order(101));
    assert(reports.size() == 1);
    assert(reports.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kRiskRejected));
    assert(reports.front().report_seq != 0);
    assert(reports.front().client_order_id == 101);
    assert(reports.front().reject_source == 1);
}

void test_unknown_cancel_has_rejection_report()
{
    Harness harness(manager());
    lumin::wire::ChildCancelMsg cancel_request{};
    cancel_request.parent_id = 88;
    cancel_request.client_order_id = 999;
    const auto reports = harness.cancel(cancel_request);
    assert(reports.size() == 1);
    assert(reports.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kCancelRejected));
    assert(reports.front().report_seq != 0);
    assert(reports.front().client_order_id == 999);
    assert(reports.front().cl_ord_id == 0);
}

void test_child_reports_and_cancel_rejection_are_ordered()
{
    Harness harness(manager(lumin::trade_gateway::FakeStockRuntime::PlaceMode::kAck, true));
    const auto reports = harness.send(order(202));
    assert(reports.size() == 1);
    assert(reports.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kAck));
    assert(reports.front().report_seq == 1);

    lumin::wire::ChildCancelMsg cancel_request{};
    cancel_request.parent_id = 88;
    cancel_request.client_order_id = 202;
    const auto cancel_reports = harness.cancel(cancel_request);
    assert(cancel_reports.size() == 1);
    assert(cancel_reports.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kCancelRejected));
    assert(cancel_reports.front().report_seq == 2);
}

void test_fill_report_does_not_backfill_ack_snapshot()
{
    Harness harness(manager(lumin::trade_gateway::FakeStockRuntime::PlaceMode::kFill));
    const auto reports = harness.send(order(303));
    assert(reports.size() == 2);
    assert(reports[0].rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kAck));
    assert(reports[0].filled_qty == 0);
    assert(reports[0].avg_fill_price == 0);
    assert(reports[1].rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kFill));
    assert(reports[1].filled_qty == reports[1].qty);
    assert(reports[1].avg_fill_price == reports[1].price);
    assert(reports[0].report_seq < reports[1].report_seq);
}

void test_child_order_requires_reservation_when_enabled()
{
    lumin::gw::ReservationLedger ledger;
    ledger.set_limits(88, 1, {100'000'000, 0});
    Harness harness(manager(),
                    std::make_shared<lumin::trade_gateway::BasicRiskChecker>(), &ledger);
    const auto rejected = harness.send(order(404));
    assert(rejected.size() == 1);
    assert(rejected.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kRiskRejected));
    assert(rejected.front().err_code == lumin::gw::ReservationLedger::kErrInsufficient);

    lumin::wire::ResvRequest request{};
    request.parent_id = 88;
    request.request_id = 1;
    request.kind = 1;
    request.op = 1;
    request.amount = 10'000'000;
    lumin::wire::ResvEvent event{};
    assert(ledger.apply(request, event) == 0 && event.err_code == 0);
    const auto accepted = harness.send(order(405));
    assert(accepted.size() == 1);
    assert(accepted.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kAck));
}

void test_reservation_rolls_back_after_adapter_reject()
{
    lumin::gw::ReservationLedger ledger;
    ledger.set_limits(88, 1, {10'000'000, 0});
    Harness harness(manager(lumin::trade_gateway::FakeStockRuntime::PlaceMode::kReject),
                    std::make_shared<lumin::trade_gateway::BasicRiskChecker>(), &ledger);
    lumin::wire::ResvRequest request{};
    request.parent_id = 88;
    request.request_id = 1;
    request.kind = 1;
    request.op = 1;
    request.amount = 10'000'000;
    lumin::wire::ResvEvent event{};
    assert(ledger.apply(request, event) == 0 && event.err_code == 0);

    const auto rejected = harness.send(order(406));
    assert(rejected.size() == 1);
    assert(rejected.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kRejected));

    // A new account session with an accepting SDK is required after a rejected
    // Adapter instance; SDK configuration belongs to the login session.
    const auto accepted = Harness(manager()).send(order(407));
    assert(accepted.size() == 1);
    assert(accepted.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kAck));
}

void test_cancel_rejected_keeps_consumed_reservation()
{
    lumin::gw::ReservationLedger ledger;
    ledger.set_limits(88, 1, {20'000'000, 0});
    Harness harness(manager(lumin::trade_gateway::FakeStockRuntime::PlaceMode::kAck, true),
                    std::make_shared<lumin::trade_gateway::BasicRiskChecker>(), &ledger);
    lumin::wire::ResvRequest request{};
    request.parent_id = 88;
    request.request_id = 1;
    request.kind = 1;
    request.op = 1;
    request.amount = 20'000'000;
    lumin::wire::ResvEvent event{};
    assert(ledger.apply(request, event) == 0 && event.err_code == 0);

    assert(harness.send(order(408)).size() == 1);
    lumin::wire::ChildCancelMsg cancel_request{};
    cancel_request.parent_id = 88;
    cancel_request.client_order_id = 408;
    const auto cancel_reports = harness.cancel(cancel_request);
    assert(cancel_reports.size() == 1);
    assert(cancel_reports.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kCancelRejected));

    assert(harness.send(order(409)).size() == 1);
    const auto exhausted = harness.send(order(410));
    assert(exhausted.size() == 1);
    assert(exhausted.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kRiskRejected));
}

void test_retry_after_bridge_restart_is_idempotent()
{
    lumin::gw::ReservationLedger ledger;
    ledger.set_limits(88, 1, {10'000'000, 0});
    Harness harness(manager(), std::make_shared<lumin::trade_gateway::BasicRiskChecker>(), &ledger);
    lumin::wire::ResvRequest request{};
    request.parent_id = 88;
    request.request_id = 1;
    request.kind = 1;
    request.op = 1;
    request.amount = 10'000'000;
    lumin::wire::ResvEvent event{};
    assert(ledger.apply(request, event) == 0 && event.err_code == 0);

    const auto first = harness.send(order(411));
    assert(first.size() == 1 && first.front().rpt_type == static_cast<uint8_t>(lumin::wire::RptType::kAck));

    // A process restart recreates the bridge maps, while GatewayCore keeps its
    // committed idempotency index. Retrying must not consume the reservation
    // a second time or emit a duplicate report.
    harness.bridge = std::make_unique<lumin::gw::ChildOrderBridge>(harness.app, *harness.core, &ledger);
    harness.app.set_child_order_handler([&harness](const lumin::wire::ChildOrderMsg& child) {
        return harness.bridge->on_child_order(child);
    });
    const auto retry = harness.send(order(411));
    assert(retry.empty());
}

}  // namespace

int main()
{
    test_risk_reject_has_sequence();
    test_unknown_cancel_has_rejection_report();
    test_child_reports_and_cancel_rejection_are_ordered();
    test_fill_report_does_not_backfill_ack_snapshot();
    test_child_order_requires_reservation_when_enabled();
    test_reservation_rolls_back_after_adapter_reject();
    test_cancel_rejected_keeps_consumed_reservation();
    test_retry_after_bridge_restart_is_idempotent();
    return 0;
}
