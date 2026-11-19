#include "lumin/trade_manager/manager.h"

#include <algorithm>
#include <cstring>

#include "comm/codec/time.h"
#include "comm/id_registry.h"

namespace lumin::trade_manager {
namespace {

uint64_t choose_id(uint64_t supplied, uint64_t& next)
{
    if (supplied != 0) {
        next = std::max(next, supplied + 1);
        return supplied;
    }
    return next++;
}

void make_command_base(TradeCommand& target,
                       uint64_t command_id,
                       uint64_t request_id,
                       uint64_t idempotency_hash,
                       uint64_t order_id,
                       uint64_t parent_id,
                       TradeCommandKind kind,
                       TradeRoute route,
                       int64_t ts_ns)
{
    target.command_id = command_id;
    target.request_id = request_id;
    target.idempotency_hash = idempotency_hash;
    target.order_id = order_id;
    target.parent_id = parent_id;
    target.kind = kind;
    target.route = route;
    target.state = CommandState::kPersisted;
    target.created_ts_ns = ts_ns;
}

void make_outbox(OutboxRecord& target,
                 const TradeCommand& command,
                 uint16_t msg_type,
                 const void* payload,
                 size_t payload_size)
{
    target = OutboxRecord{};
    target.command_id = command.command_id;
    target.order_id = command.order_id;
    target.request_id = command.request_id;
    target.kind = command.kind;
    target.route = command.route;
    target.msg_type = msg_type;
    target.payload_size = static_cast<uint16_t>(payload_size);
    std::memcpy(target.payload.data(), payload, payload_size);
}

}  // namespace

TradeManagerCore::TradeManagerCore(std::shared_ptr<TradeRepository> repository) : repository_(std::move(repository)) {}

TradeManagerCore::~TradeManagerCore() = default;

int TradeManagerCore::submit_order(wire::TradeOrderCommand command, CommandAck& ack)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (repository_ == nullptr || command.qty <= 0 || command.acct_id == 0 || command.symbol[0] == '\0') {
        return kTmErrInvalidArgument;
    }
    command.command_id = choose_id(command.command_id, next_command_id_);
    command.order_id = choose_id(command.order_id, next_order_id_);
    command.client_order_id = choose_id(command.client_order_id, next_client_order_id_);
    if (command.ts_ns == 0) command.ts_ns = static_cast<int64_t>(command.command_id);

    TradeCommand metadata{};
    make_command_base(metadata,
                      command.command_id,
                      command.request_id,
                      command.idempotency_hash,
                      command.order_id,
                      command.parent_id,
                      TradeCommandKind::kOrder,
                      TradeRoute::kGateway,
                      command.ts_ns);
    TradeOrder order{};
    order.order_id = command.order_id;
    order.parent_id = command.parent_id;
    order.client_order_id = command.client_order_id;
    order.acct_id = command.acct_id;
    order.prod_id = command.prod_id;
    order.symbol = read_symbol(command.symbol, sizeof(command.symbol));
    order.kind = command.parent_id == 0 ? OrderKind::kOrdinary : OrderKind::kChild;
    order.biz = command.biz;
    order.side = command.side;
    order.type = command.type;
    order.price = command.price;
    order.qty = command.qty;
    order.created_ts_ns = command.ts_ns;
    order.updated_ts_ns = command.ts_ns;

    OutboxRecord outbox{};
    make_outbox(outbox,
                metadata,
                static_cast<uint16_t>(comm::MsgType::kTradeOrderCommand),
                &command,
                sizeof(command));
    const int result = repository_->persist_command(metadata, order, outbox, ack, nullptr);
    if (result == kTmErrDuplicate) {
        ack.duplicate = 1;
        return 0;
    }
    return result;
}

int TradeManagerCore::submit_cancel(wire::TradeCancelCommand command, CommandAck& ack)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (repository_ == nullptr || command.client_order_id == 0) return kTmErrInvalidArgument;
    command.command_id = choose_id(command.command_id, next_command_id_);
    if (command.order_id == 0) command.order_id = command.client_order_id;
    if (command.request_id == 0) command.request_id = command.command_id;

    TradeCommand metadata{};
    make_command_base(metadata,
                      command.command_id,
                      command.request_id,
                      command.idempotency_hash,
                      command.order_id,
                      0,
                      TradeCommandKind::kCancel,
                      TradeRoute::kGateway,
                      lumin::codec::epoch_ns_now());
    TradeOrder order{};
    order.order_id = command.order_id;
    order.client_order_id = command.client_order_id;
    OutboxRecord outbox{};
    make_outbox(outbox,
                metadata,
                static_cast<uint16_t>(comm::MsgType::kTradeCancelCommand),
                &command,
                sizeof(command));
    const int result = repository_->persist_command(metadata, order, outbox, ack, nullptr);
    if (result == kTmErrDuplicate) {
        ack.duplicate = 1;
        return 0;
    }
    return result;
}

int TradeManagerCore::submit_entity(wire::TradeEntityCommand command, CommandAck& ack)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (repository_ == nullptr ||
        (command.control.action == 1 && command.control.acct_id == 0) ||
        (command.control.entity_id == 0 && command.control.action != 1))
        return kTmErrInvalidArgument;
    command.command_id = choose_id(command.command_id, next_command_id_);
    command.request_id = command.request_id == 0 ? command.command_id : command.request_id;
    if (command.control.entity_id == 0) command.control.entity_id = choose_id(0, next_order_id_);
    // Parent rows share the repository's order-id key space, so advance the
    // client-order allocator past an auto/generated parent id as well. This
    // keeps ordinary order_id and client_order_id aligned for the gateway
    // report lookup even when a parent is created before the next order.
    if (command.control.action == 1) {
        next_client_order_id_ = std::max(next_client_order_id_, command.control.entity_id + 1);
    }
    if (command.control.ctrl_id == 0) command.control.ctrl_id = command.command_id;

    TradeCommand metadata{};
    make_command_base(metadata,
                      command.command_id,
                      command.request_id,
                      command.idempotency_hash,
                      command.control.entity_id,
                      command.control.entity_id,
                      TradeCommandKind::kEntity,
                      command.control.entity == 2 ? TradeRoute::kT0 : TradeRoute::kStrategy,
                      lumin::codec::epoch_ns_now());
    TradeOrder order{};
    order.order_id = command.control.entity_id;
    order.parent_id = command.control.entity_id;
    order.acct_id = command.control.acct_id;
    order.prod_id = command.control.prod_id;
    order.symbol = read_symbol(command.control.symbol, sizeof(command.control.symbol));
    order.kind = command.control.entity == 2 ? OrderKind::kT0 : OrderKind::kParent;
    order.side = command.control.side;
    order.biz = command.control.biz;
    order.qty = command.control.total_qty;
    order.created_ts_ns = metadata.created_ts_ns;
    order.updated_ts_ns = metadata.created_ts_ns;

    OutboxRecord outbox{};
    make_outbox(outbox,
                metadata,
                static_cast<uint16_t>(comm::MsgType::kTradeEntityCommand),
                &command,
                sizeof(command));
    const int result = repository_->persist_command(metadata, order, outbox, ack, nullptr);
    if (result == kTmErrDuplicate) {
        ack.duplicate = 1;
        return 0;
    }
    return result;
}

int TradeManagerCore::dispatch_once(int64_t now_ns, int64_t retry_delay_ns, OutboxTransport& transport)
{
    if (repository_ == nullptr || retry_delay_ns < 0) return kTmErrInvalidArgument;
    OutboxRecord outbox{};
    const int claim_result = repository_->claim_outbox(now_ns, outbox);
    if (claim_result != 0) return claim_result;
    const int send_result = transport.send(outbox);
    if (send_result == 0) return repository_->mark_outbox_dispatched(outbox.outbox_id, now_ns);
    const int64_t next_attempt = now_ns + retry_delay_ns;
    const int retry_result = repository_->mark_outbox_retry(outbox.outbox_id, send_result, next_attempt);
    return retry_result == 0 ? send_result : retry_result;
}

uint64_t TradeManagerCore::next_command_id()
{
    return next_command_id_++;
}

uint64_t TradeManagerCore::next_order_id()
{
    return next_order_id_++;
}

uint64_t TradeManagerCore::next_client_order_id()
{
    return next_client_order_id_++;
}

}  // namespace lumin::trade_manager
