#include "lumin/trade_manager/ipc.h"
#include "lumin/trade_manager/jobs.h"

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <limits>
#include <optional>
#include <thread>
#include <unistd.h>

namespace {

using lumin::trade_manager::CommandAck;
using lumin::trade_manager::MemoryTradeRepository;
using lumin::trade_manager::OutboxRecord;
using lumin::trade_manager::OutboxTransport;
using lumin::trade_manager::TradeProjector;
using lumin::trade_manager::TradeManagerCore;

class Transport final : public OutboxTransport {
public:
    int send(const OutboxRecord& record) override
    {
        last = record;
        ++calls;
        return result;
    }

    int result = 0;
    int calls = 0;
    OutboxRecord last{};
};

lumin::wire::TradeOrderCommand make_order()
{
    lumin::wire::TradeOrderCommand command{};
    command.command_id = 100;
    command.order_id = 200;
    command.request_id = 300;
    command.idempotency_hash = 400;
    command.acct_id = 7;
    command.prod_id = 1;
    std::strncpy(command.symbol, "600519", sizeof(command.symbol) - 1);
    command.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    command.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    command.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    command.price = 1'688'000;
    command.qty = 100;
    command.ts_ns = 1'000;
    return command;
}

void test_idempotency_and_outbox()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    const auto command = make_order();
    CommandAck first{};
    assert(manager.submit_order(command, first) == 0);
    assert(first.command_id == 100);
    assert(first.state == lumin::trade_manager::CommandState::kDispatchPending);
    assert(repository->command_count() == 1);
    assert(repository->outbox_count() == 1);

    CommandAck duplicate{};
    assert(manager.submit_order(command, duplicate) == 0);
    assert(duplicate.duplicate == 1);
    assert(repository->command_count() == 1);
    assert(repository->outbox_count() == 1);

    Transport transport;
    transport.result = 70001;
    assert(manager.dispatch_once(1'000, 50, transport) == 70001);
    assert(repository->pending_outbox_count() == 1);
    transport.result = 0;
    assert(manager.dispatch_once(1'100, 50, transport) == 0);
    assert(repository->pending_outbox_count() == 0);
    assert(transport.last.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kTradeOrderCommand));
    assert(transport.last.payload_size == sizeof(lumin::wire::TradeOrderCommand));
}

void test_dispatch_lease_recovery()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    auto command = make_order();
    CommandAck ack{};
    assert(manager.submit_order(command, ack) == 0);

    OutboxRecord first{};
    assert(repository->claim_outbox(1'000, first) == 0);
    assert(first.attempts == 1);

    // A live lease prevents two workers from sending the same row at once.
    OutboxRecord concurrent{};
    assert(repository->claim_outbox(1'001, concurrent) == lumin::trade_manager::kTmErrNoData);

    // After the lease expires, a replacement worker can reclaim the in-flight
    // row even though the original process never called mark_*().
    OutboxRecord recovered{};
    assert(repository->claim_outbox(lumin::trade_manager::kTmDispatchLeaseNs + 1'000, recovered) == 0);
    assert(recovered.outbox_id == first.outbox_id);
    assert(recovered.attempts == 2);
    assert(repository->mark_outbox_dispatched(recovered.outbox_id, recovered.next_attempt_ts_ns) == 0);
}

void test_projection_idempotency_and_versions()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    auto command = make_order();
    CommandAck ack{};
    assert(manager.submit_order(command, ack) == 0);
    lumin::trade_manager::TradeProjector projector(repository);

    lumin::wire::ChildOrderMsg child{};
    child.parent_id = 900;
    child.client_order_id = 901;
    child.acct_id = 7;
    child.prod_id = 1;
    std::strncpy(child.symbol, "600519", sizeof(child.symbol) - 1);
    child.qty = 100;
    child.price = 1'688'000;
    bool applied = false;
    assert(projector.apply_child_order(child, 0xABCDEF, applied) == 0);
    assert(applied);
    assert(projector.apply_child_order(child, 0xABCDEF, applied) == 0);
    assert(!applied);

    lumin::wire::ExecutionReport report{};
    report.client_order_id = child.client_order_id;
    // Gateway assigns a distinct physical cl_ord_id; the manager must resolve
    // the report back to the durable child row through client_order_id.
    report.cl_ord_id = 9'999;
    report.parent_id = child.parent_id;
    report.report_seq = 20;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    report.qty = 40;
    report.filled_qty = 40;
    report.price = child.price;
    report.avg_fill_price = child.price;
    report.fill_no = 77;
    assert(projector.apply_execution_report(report, 2, applied) == 0);
    assert(applied);
    assert(projector.apply_execution_report(report, 2, applied) == 0);
    assert(!applied);

    lumin::wire::ExecutionReport old_report = report;
    old_report.report_seq = 10;
    old_report.filled_qty = 10;
    old_report.fill_no = 78;
    assert(projector.apply_execution_report(old_report, 3, applied) == 0);
    assert(!applied);
    lumin::trade_manager::TradeOrder order{};
    assert(repository->get_order(child.client_order_id, order));
    assert(order.cl_ord_id == report.cl_ord_id);
    assert(order.version == 20);
    assert(order.filled_qty == 40);
    assert(repository->fill_count() == 2);

    // A report can race the child-order projection during recovery.  The
    // durable business key is still client_order_id; do not materialize a
    // phantom order under the gateway's physical cl_ord_id.
    auto recovery_repository = std::make_shared<MemoryTradeRepository>();
    TradeProjector recovery_projector(recovery_repository);
    auto early = report;
    early.client_order_id = 1901;
    early.cl_ord_id = 9901;
    early.parent_id = 1900;
    early.report_seq = 1;
    early.fill_no = 1;
    early.qty = 10;
    early.filled_qty = 10;
    assert(recovery_projector.apply_execution_report(early, 9001, applied) == 0);
    lumin::trade_manager::TradeOrder recovered{};
    assert(recovery_repository->get_order(1901, recovered));
    assert(recovered.order_id == 1901);
    assert(recovered.cl_ord_id == 9901);
    assert(!recovery_repository->get_order(9901, recovered));
}

void test_wire_frame_roundtrip()
{
    using Publisher = lumin::gw::FramePublisher<SpscPublisher, SpscSubscriber>;
    using Subscriber = lumin::gw::FrameSubscriber<SpscSubscriber>;
    Publisher publisher;
    Subscriber subscriber;
    lumin::gw::Timing timing;
    timing.heartbeat_ms = 1'000'000;
    assert(publisher.create_or_recover(1 << 16, "tm-test", MemoryType::Thread, timing) == 0);
    assert(subscriber.attach(publisher.shm(), lumin::gw::PopMode::kCopy, timing) == 0);
    const auto command = make_order();
    assert(publisher.push(static_cast<uint16_t>(lumin::comm::MsgType::kTradeOrderCommand),
                          lumin::comm::kSrcTradeManager,
                          &command,
                          sizeof(command)) == 0);
    lumin::gw::Frame frame{};
    assert(subscriber.pop_frame(frame) == 0);
    assert(frame.hdr.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kTradeOrderCommand));
    assert(frame.body_len == sizeof(command));
    lumin::wire::TradeOrderCommand decoded{};
    std::memcpy(&decoded, frame.body, sizeof(decoded));
    assert(decoded.order_id == command.order_id);
    assert(decoded.idempotency_hash == command.idempotency_hash);
}

void test_shared_ipc_retries_before_resubscribing()
{
    struct SharedDirectory {
        std::optional<std::string> previous;
        std::string path;
        SharedDirectory()
        {
            if (const char* value = std::getenv("LUMIN_SHARED_MEMORY_PREFIX")) previous = value;
            path = (std::filesystem::temp_directory_path() /
                    ("lumin-manager-ipc-" + std::to_string(::getpid()) + "-" + std::to_string(get_ns_monotonic()))).string();
            assert(::setenv("LUMIN_SHARED_MEMORY_PREFIX", path.c_str(), 1) == 0);
        }
        ~SharedDirectory()
        {
            if (previous) (void)::setenv("LUMIN_SHARED_MEMORY_PREFIX", previous->c_str(), 1);
            else (void)::unsetenv("LUMIN_SHARED_MEMORY_PREFIX");
            std::filesystem::remove_all(path);
        }
    } directory;

    using Publisher = lumin::gw::FramePublisher<Pulisher, Subscriber>;
    Publisher engine;
    Publisher gateway;
    lumin::trade_manager::IpcConfig config;
    config.topic_suffix = "-retry";
    config.timing.silence_ms = 10;
    config.timing.retry_ms = 1;
    engine.set_src_id(lumin::comm::kSrcEngine);
    gateway.set_src_id(lumin::comm::kSrcGateway);
    assert(engine.create_or_recover(lumin::gw::kCapEngEvt,
                                   std::string(lumin::gw::kTopicEngEvt) + config.topic_suffix,
                                   MemoryType::Shared, config.timing) == 0);
    assert(gateway.create_or_recover(lumin::gw::kCapGwReports,
                                    std::string(lumin::gw::kTopicGwReports) + config.topic_suffix,
                                    MemoryType::Shared, config.timing) == 0);
    lumin::trade_manager::IpcEventConsumer consumer;
    assert(consumer.try_init(config) == 0);
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeProjector healthy(repository);
    TradeProjector unavailable(nullptr);
    auto wait_poll = [&](TradeProjector& projector, size_t wanted) {
        size_t count = 0;
        for (size_t attempt = 0; attempt < 200 && count < wanted; ++attempt) {
            count += consumer.poll(projector, wanted - count);
            if (count < wanted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return count;
    };

    // Heartbeats need no projection, so this failure exercises checkpoint
    // persistence after pop. Retrying must retain the original boot/sequence.
    assert(engine.send_heartbeat_if_due(get_ns_monotonic()) == 0);
    assert(gateway.send_heartbeat_if_due(get_ns_monotonic()) == 0);
    for (size_t attempt = 0; attempt < 200 && !consumer.stale(); ++attempt) {
        assert(consumer.poll(unavailable, 1) == 0);
        if (!consumer.stale()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(consumer.stale());
    assert(wait_poll(healthy, 2) == 2);
    lumin::trade_manager::StreamCheckpoint checkpoint{};
    assert(repository->load_checkpoint("lumin.eng.evt", lumin::comm::kSrcEngine, checkpoint) == 0);
    assert(checkpoint.boot_id == engine.boot_id());
    assert(checkpoint.last_seq == 1);

    lumin::wire::ChildOrderMsg first{};
    first.client_order_id = 91001;
    first.acct_id = 7;
    first.qty = 10;
    first.price = 1'000'000;
    auto second = first;
    second.client_order_id = 91002;
    assert(engine.push(static_cast<uint16_t>(lumin::comm::MsgType::kChildOrder),
                       lumin::comm::kSrcEngine, &first, sizeof(first)) == 0);
    assert(engine.push(static_cast<uint16_t>(lumin::comm::MsgType::kChildOrder),
                       lumin::comm::kSrcEngine, &second, sizeof(second)) == 0);
    for (size_t attempt = 0; attempt < 200 && !consumer.stale(); ++attempt) {
        assert(consumer.poll(unavailable, 1) == 0);
        if (!consumer.stale()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(consumer.stale());
    // Slow repository work outlasts silence_ms while the second report is
    // queued. Both the pending frame and its backlog must survive; reconnecting
    // before draining would move the subscriber past that second frame.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const uint64_t reconnects = consumer.resubscribe_count();
    assert(wait_poll(healthy, 1) == 1);
    assert(wait_poll(healthy, 1) == 1);
    assert(consumer.resubscribe_count() == reconnects);
    lumin::trade_manager::TradeOrder order{};
    assert(repository->get_order(first.client_order_id, order));
    assert(repository->get_order(second.client_order_id, order));
    std::vector<lumin::trade_manager::TradeOrder> orders;
    assert(repository->list_orders(7, 0, 10, orders) == 0 && orders.size() == 2);
    assert(repository->load_checkpoint("lumin.eng.evt", lumin::comm::kSrcEngine, checkpoint) == 0);
    assert(checkpoint.last_seq == 3 && checkpoint.boot_id == engine.boot_id());
}

void test_entity_action_reuses_parent()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    lumin::wire::TradeEntityCommand create{};
    create.command_id = 500;
    create.request_id = 501;
    create.idempotency_hash = 502;
    create.control.entity_id = 900;
    create.control.acct_id = 7;
    create.control.entity = 1;
    create.control.action = 1;
    create.control.total_qty = 100;
    std::strncpy(create.control.symbol, "600519", sizeof(create.control.symbol) - 1);
    CommandAck create_ack{};
    assert(manager.submit_entity(create, create_ack) == 0);
    assert(create_ack.parent_id == 900);

    lumin::wire::TradeEntityCommand action{};
    action.command_id = 503;
    action.request_id = 504;
    action.idempotency_hash = 505;
    action.control.entity_id = 900;
    action.control.entity = 1;
    action.control.action = 2;
    CommandAck action_ack{};
    assert(manager.submit_entity(action, action_ack) == 0);
    assert(action_ack.parent_id == 900);
    assert(repository->command_count() == 2);
    assert(repository->outbox_count() == 2);

    lumin::wire::TradeEntityCommand t0 = create;
    t0.command_id = 600;
    t0.request_id = 601;
    t0.idempotency_hash = 602;
    t0.control.entity_id = 0x8000000100000001ULL;
    t0.control.entity = 2;
    t0.control.action = 1;
    CommandAck t0_ack{};
    assert(manager.submit_entity(t0, t0_ack) == 0);
    Transport transport;
    assert(manager.dispatch_once(1'000, 0, transport) == 0);
    assert(manager.dispatch_once(1'001, 0, transport) == 0);
    assert(manager.dispatch_once(1'002, 0, transport) == 0);
    assert(transport.last.route == lumin::trade_manager::TradeRoute::kT0);
    assert(transport.last.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kTradeEntityCommand));
}

void test_parent_id_does_not_desynchronize_order_ids()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);

    lumin::wire::TradeEntityCommand parent{};
    parent.request_id = 1;
    parent.idempotency_hash = 2;
    parent.control.acct_id = 7;
    parent.control.entity = 1;
    parent.control.action = 1;
    parent.control.total_qty = 100;
    parent.control.time_start_ns = 1;
    parent.control.time_end_ns = 2;
    std::strncpy(parent.control.symbol, "600519", sizeof(parent.control.symbol) - 1);
    CommandAck parent_ack{};
    assert(manager.submit_entity(parent, parent_ack) == 0);

    auto order = make_order();
    order.command_id = 0;
    order.order_id = 0;
    order.client_order_id = 0;
    order.request_id = 3;
    order.idempotency_hash = 4;
    CommandAck order_ack{};
    assert(manager.submit_order(order, order_ack) == 0);
    assert(order_ack.order_id == order_ack.command_id);
    lumin::trade_manager::TradeOrder stored{};
    assert(repository->get_order(order_ack.order_id, stored));
    assert(stored.client_order_id == stored.order_id);
}

void test_history_queries()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeManagerCore manager(repository);
    auto command = make_order();
    CommandAck ack{};
    assert(manager.submit_order(command, ack) == 0);
    TradeProjector projector(repository);

    lumin::wire::ExecutionReport report{};
    report.client_order_id = command.client_order_id;
    report.cl_ord_id = command.order_id;
    report.acct_id = command.acct_id;
    report.prod_id = command.prod_id;
    std::strncpy(report.symbol, "600519", sizeof(report.symbol) - 1);
    report.side = command.side;
    report.report_seq = 1;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    report.price = command.price;
    report.qty = 25;
    report.filled_qty = 25;
    report.fill_no = 9001;
    report.ts_ns = 123;
    bool applied = false;
    assert(projector.apply_execution_report(report, 7001, applied) == 0);

    std::vector<lumin::trade_manager::TradeOrder> orders;
    assert(repository->list_orders(command.acct_id, 0, 10, orders) == 0);
    assert(orders.size() == 1);
    assert(orders.front().filled_qty == 25);
    assert(orders.front().state == lumin::trade_manager::OrderState::kPartFilled);

    std::vector<lumin::trade_manager::TradeFill> fills;
    assert(repository->list_fills(command.acct_id, command.order_id, 10, fills) == 0);
    assert(fills.size() == 1);
    assert(fills.front().fill_no == 9001);
    assert(fills.front().symbol == "600519");

    // report.qty is the per-fill increment; the order remains partial until
    // cumulative filled_qty reaches the original command quantity.
    auto partial = report;
    partial.report_seq = 2;
    partial.fill_no = 9002;
    partial.qty = 25;
    partial.filled_qty = 50;
    assert(projector.apply_execution_report(partial, 7002, applied) == 0);
    assert(repository->get_order(command.order_id, orders.front()));
    assert(orders.front().qty == command.qty);
    assert(orders.front().state == lumin::trade_manager::OrderState::kPartFilled);

    auto cancel_rejected = partial;
    cancel_rejected.report_seq = 3;
    cancel_rejected.fill_no = 0;
    cancel_rejected.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kCancelRejected);
    assert(projector.apply_execution_report(cancel_rejected, 7003, applied) == 0);
    assert(repository->get_order(command.order_id, orders.front()));
    assert(orders.front().state == lumin::trade_manager::OrderState::kPartFilled);

    auto final_fill = partial;
    final_fill.report_seq = 4;
    final_fill.fill_no = 9004;
    final_fill.qty = 50;
    final_fill.filled_qty = 100;
    assert(projector.apply_execution_report(final_fill, 7004, applied) == 0);
    assert(repository->get_order(command.order_id, orders.front()));
    assert(orders.front().state == lumin::trade_manager::OrderState::kFilled);

    lumin::trade_manager::StreamCheckpoint checkpoint{};
    checkpoint.stream_name = "lumin.gw.reports";
    checkpoint.source_id = 0;  // trade_gateway 的固定 source_id
    checkpoint.boot_id = 11;
    checkpoint.last_seq = 99;
    checkpoint.holes = 3;
    checkpoint.updated_ts_ns = 1234;
    assert(repository->save_checkpoint(checkpoint) == 0);
    lumin::trade_manager::StreamCheckpoint restored{};
    assert(repository->load_checkpoint(checkpoint.stream_name, checkpoint.source_id, restored) == 0);
    assert(restored.boot_id == 11 && restored.last_seq == 99 && restored.holes == 3);
}

void test_lifecycle_jobs()
{
    auto repository = std::make_shared<MemoryTradeRepository>();
    TradeProjector projector(repository);
    lumin::wire::ChildOrderMsg child{};
    child.parent_id = 0;
    child.client_order_id = 901;
    child.acct_id = 7;
    child.prod_id = 1;
    child.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    std::strncpy(child.symbol, "600519", sizeof(child.symbol) - 1);
    child.qty = 100;
    child.price = 1'000'000;
    child.signal_ts_ns = 100;
    bool applied = false;
    assert(projector.apply_child_order(child, 8001, applied) == 0 && applied);

    lumin::wire::ExecutionReport first{};
    first.client_order_id = child.client_order_id;
    first.cl_ord_id = child.client_order_id;
    first.acct_id = child.acct_id;
    first.prod_id = child.prod_id;
    first.side = child.side;
    std::strncpy(first.symbol, child.symbol, sizeof(first.symbol) - 1);
    first.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    first.report_seq = 1;
    first.fill_no = 9101;
    first.price = 1'000'000;
    first.qty = 40;
    first.filled_qty = 40;
    first.avg_fill_price = first.price;
    first.ts_ns = 101;
    assert(projector.apply_execution_report(first, 8002, applied) == 0 && applied);
    auto second = first;
    second.report_seq = 2;
    second.fill_no = 9102;
    second.price = 1'100'000;
    second.qty = 60;
    second.filled_qty = 100;
    second.avg_fill_price = 1'060'000;
    second.ts_ns = 102;
    assert(projector.apply_execution_report(second, 8003, applied) == 0 && applied);

    lumin::trade_manager::TradeLifecycleJobs jobs(repository);
    lumin::trade_manager::SettlementInput input;
    input.account_id = 7;
    input.trading_day = "2026-11-18";
    input.opening_cash_e4 = 100'000'000;
    input.mark_price_e4["600519"] = 1'100'000;
    lumin::trade_manager::AccountSnapshot settled;
    assert(jobs.settle(input, settled) == 0);
    assert(settled.cash_e4 == -6'000'000);
    assert(settled.positions.at("600519") == 100);
    assert(settled.position_value_e4 == 110'000'000);
    assert(settled.total_asset_e4 == 104'000'000);

    lumin::trade_manager::PerformanceInput performance_input;
    performance_input.settlement = input;
    performance_input.opening_asset_e4 = 100'000'000;
    lumin::trade_manager::PerformanceSnapshot performance;
    assert(jobs.performance(performance_input, performance) == 0);
    assert(performance.realized_pnl_e4 == 0);
    assert(performance.unrealized_pnl_e4 == 4'000'000);
    assert(performance.net_pnl_e4 == 4'000'000);
    assert(performance.return_ppm == 40'000);

    std::vector<lumin::trade_manager::BrokerOrderFact> broker_orders{{901, lumin::trade_manager::OrderState::kFilled, 100, 100, 1'060'000}};
    std::vector<lumin::trade_manager::BrokerFillFact> broker_fills{{9101, 901, 7, "600519", child.side, 1'000'000, 40, 0},
                                                                    {9102, 901, 7, "600519", child.side, 1'100'000, 60, 0}};
    lumin::trade_manager::ReconciliationBatch batch;
    assert(jobs.reconcile(input, broker_orders, broker_fills, 70001, batch) == 0);
    assert(batch.matched && batch.items.empty());
    broker_orders.front().filled_qty = 90;
    assert(jobs.reconcile(input, broker_orders, broker_fills, 70002, batch) == 0);
    assert(!batch.matched && batch.items.size() == 1);
    assert(batch.items.front().kind == lumin::trade_manager::ReconciliationItemKind::kOrderMismatch);
}

}  // namespace

int main()
{
    test_idempotency_and_outbox();
    test_dispatch_lease_recovery();
    test_projection_idempotency_and_versions();
    test_wire_frame_roundtrip();
    test_shared_ipc_retries_before_resubscribing();
    test_entity_action_reuses_parent();
    test_parent_id_does_not_desynchronize_order_ids();
    test_history_queries();
    test_lifecycle_jobs();
    return 0;
}
