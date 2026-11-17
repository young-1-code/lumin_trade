#include "lumin/trade_manager/ipc.h"

#include <cassert>
#include <cstring>
#include <memory>

namespace {

using lumin::trade_manager::CommandAck;
using lumin::trade_manager::MemoryTradeRepository;
using lumin::trade_manager::OutboxRecord;
using lumin::trade_manager::OutboxTransport;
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
    report.cl_ord_id = child.client_order_id;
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
    assert(order.version == 20);
    assert(order.filled_qty == 40);
    assert(repository->fill_count() == 2);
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
}

}  // namespace

int main()
{
    test_idempotency_and_outbox();
    test_projection_idempotency_and_versions();
    test_wire_frame_roundtrip();
    test_entity_action_reuses_parent();
    return 0;
}
