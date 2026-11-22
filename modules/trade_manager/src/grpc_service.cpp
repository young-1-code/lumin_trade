#include "lumin/trade_manager/grpc_service.h"

#include <cstdio>
#include <cstring>
#include <chrono>
#include <string>
#include <utility>

#include "comm/id_registry.h"

namespace lumin::trade_manager {
namespace {

const char* state_name(CommandState state)
{
    switch (state) {
        case CommandState::kPersisted: return "PERSISTED";
        case CommandState::kDispatchPending: return "DISPATCH_PENDING";
        case CommandState::kDispatched: return "DISPATCHED";
        case CommandState::kAccepted: return "ACCEPTED";
        case CommandState::kRejected: return "REJECTED";
    }
    return "UNKNOWN";
}

std::string digest(uint64_t value)
{
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

uint8_t order_type(const std::string& value)
{
    if (value == "limit") return static_cast<uint8_t>(wire::OrdType::kLimit);
    if (value == "market_opponent") return static_cast<uint8_t>(wire::OrdType::kMarketOpponent);
    if (value == "market_own_best") return static_cast<uint8_t>(wire::OrdType::kMarketOwnBest);
    // Keep the BFF's public aliases explicit at the service boundary rather
    // than silently treating an unknown order type as a limit order.
    if (value == "counterparty" || value == "market") {
        return static_cast<uint8_t>(wire::OrdType::kMarketOpponent);
    }
    if (value == "queue") return static_cast<uint8_t>(wire::OrdType::kMarketOwnBest);
    return 0;
}

uint8_t biz_type(const std::string& value)
{
    if (value.empty() || value == "spot") return static_cast<uint8_t>(wire::Biz::kSpot);
    if (value == "margin") return static_cast<uint8_t>(wire::Biz::kFinBuy);
    if (value == "future") return static_cast<uint8_t>(wire::Biz::kFuture);
    return 0;
}

uint8_t action_type(uint32_t action)
{
    // Entity action 1 is CreateParent and must not be accepted by the
    // ParentAction RPC.  The remaining values are Start..Amend (2..6).
    return action >= 2 && action <= 6 ? static_cast<uint8_t>(action) : 0;
}

}  // namespace

TradeManagerGrpcService::TradeManagerGrpcService(TradeManagerCore& core, std::string auth_token)
    : core_(core), auth_token_(std::move(auth_token)) {}

bool TradeManagerGrpcService::authorized(const grpc::ServerContext* context) const
{
    if (auth_token_.empty()) return true;
    if (context == nullptr) return false;
    const auto metadata = context->client_metadata();
    const auto it = metadata.find("x-lumin-service-token");
    if (it == metadata.end()) return false;
    return std::string(it->second.data(), it->second.size()) == auth_token_;
}

grpc::Status TradeManagerGrpcService::PlaceOrder(grpc::ServerContext* context,
                                                 const lumin::trading::v1::TradePlaceOrderReq* request,
                                                 lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    const uint8_t mapped_order_type = request == nullptr ? 0 : order_type(request->order_type());
    const uint8_t mapped_biz_type = request == nullptr ? 0 : biz_type(request->biz_type());
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->symbol().empty() || request->symbol().size() >= 16 || request->quantity() <= 0 ||
        request->price_e4() <= 0 || mapped_order_type == 0 || mapped_biz_type == 0 ||
        !valid_side(request->side())) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid trade order");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeOrderCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    // Allocators are process-local, while the repository survives a restart.
    // Derive externally visible IDs from the scoped idempotency key so a new
    // manager instance cannot reuse command/order 1 and collide with MySQL.
    command.command_id = hash_key("order-command:" + std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.order_id = allocate_scoped_id(static_cast<uint32_t>(request->account_id()), "order:" + request->idempotency_key(), 1);
    if (command.order_id == 0) {
        return grpc::Status(grpc::StatusCode::RESOURCE_EXHAUSTED, "unable to allocate durable order id");
    }
    command.client_order_id = command.order_id;
    command.acct_id = static_cast<uint32_t>(request->account_id());
    command.prod_id = request->product_id();
    std::strncpy(command.symbol, request->symbol().c_str(), sizeof(command.symbol) - 1);
    command.side = request->side() == lumin::trading::v1::SELL ? static_cast<uint8_t>(wire::Side::kSell)
                                                                : static_cast<uint8_t>(wire::Side::kBuy);
    command.type = mapped_order_type;
    command.biz = mapped_biz_type;
    command.source = request->source() == 2 ? static_cast<uint8_t>(wire::TradeCommandSource::kExternal)
                                            : static_cast<uint8_t>(wire::TradeCommandSource::kWeb);
    command.price = request->price_e4();
    command.qty = request->quantity();
    command.ts_ns = command.request_id;
    CommandAck ack{};
    const int result = core_.submit_order(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "trade command rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

grpc::Status TradeManagerGrpcService::CancelOrder(grpc::ServerContext* context,
                                                  const lumin::trading::v1::TradeCancelOrderReq* request,
                                                  lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->client_order_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT,
                            "account_id, client_order_id and idempotency_key are required");
    }
    TradeOrder order{};
    const auto repository = core_.repository();
    if (!repository || !repository->get_order(request->order_id() == 0 ? request->client_order_id() : request->order_id(), order) ||
        order.acct_id != request->account_id()) {
        return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "order account ownership check failed");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeCancelCommand command{};
    command.command_id = hash_key("cancel-command:" + std::to_string(request->account_id()) + ":" +
                                 request->idempotency_key());
    command.order_id = request->order_id();
    command.client_order_id = request->client_order_id();
    command.cl_ord_id = request->cl_ord_id();
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.reason = static_cast<uint8_t>(request->reason());
    CommandAck ack{};
    const int result = core_.submit_cancel(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "cancel command rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

grpc::Status TradeManagerGrpcService::CreateParent(grpc::ServerContext* context,
                                                   const lumin::trading::v1::TradeCreateParentReq* request,
                                                   lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->symbol().empty() || request->symbol().size() >= 16 || request->target_qty() <= 0 ||
        request->price_limit_e4() < 0 || request->time_start_ns() <= 0 ||
        request->time_end_ns() <= request->time_start_ns() ||
        !valid_side(request->side()) || request->algo() < 1 || request->algo() > 4) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent order");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.command_id = hash_key("parent-command:" + std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.control.entity_id = allocate_scoped_id(static_cast<uint32_t>(request->account_id()), "parent:" + request->idempotency_key(), 1);
    if (command.control.entity_id == 0) {
        return grpc::Status(grpc::StatusCode::RESOURCE_EXHAUSTED, "unable to allocate durable parent id");
    }
    command.control.ctrl_id = command.command_id;
    command.control.acct_id = static_cast<uint32_t>(request->account_id());
    command.control.prod_id = request->product_id();
    command.control.entity = 1;
    command.control.action = 1;
    command.control.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    command.control.side = request->side() == lumin::trading::v1::SELL ? static_cast<uint8_t>(wire::Side::kSell)
                                                                        : static_cast<uint8_t>(wire::Side::kBuy);
    command.control.algo = static_cast<uint8_t>(request->algo());
    command.control.total_qty = request->target_qty();
    command.control.price_lo = request->price_limit_e4();
    command.control.price_hi = request->price_limit_e4();
    command.control.time_start_ns = request->time_start_ns();
    command.control.time_end_ns = request->time_end_ns();
    std::strncpy(command.control.symbol, request->symbol().c_str(), sizeof(command.control.symbol) - 1);
    CommandAck ack{};
    const int result = core_.submit_entity(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "parent command rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

grpc::Status TradeManagerGrpcService::ParentAction(grpc::ServerContext* context,
                                                   const lumin::trading::v1::TradeParentActionReq* request,
                                                   lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->parent_id() == 0 || action_type(request->action()) == 0 ||
        request->remaining_qty() < 0 || request->price_limit_e4() < 0 ||
        (request->action() == 6 && request->remaining_qty() == 0)) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent action");
    }
    TradeOrder parent{};
    const auto repository = core_.repository();
    if (!repository || !repository->get_order(request->parent_id(), parent) ||
        parent.acct_id != request->account_id()) {
        return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "parent account ownership check failed");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" +
                                        std::to_string(request->parent_id()) + ":" + request->idempotency_key());
    command.command_id = hash_key("parent-action:" + std::to_string(request->account_id()) + ":" +
                                  std::to_string(request->parent_id()) + ":" + request->idempotency_key());
    command.control.ctrl_id = command.command_id;
    command.control.entity_id = request->parent_id();
    command.control.entity = 1;
    command.control.action = action_type(request->action());
    command.control.acct_id = static_cast<uint32_t>(request->account_id());
    command.control.total_qty = request->remaining_qty();
    command.control.price_lo = request->price_limit_e4();
    command.control.price_hi = request->price_limit_e4();
    CommandAck ack{};
    const int result = core_.submit_entity(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "parent action rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

grpc::Status TradeManagerGrpcService::CreateT0(grpc::ServerContext* context,
                                               const lumin::trading::v1::TradeCreateT0Req* request,
                                               lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->symbol().empty() || request->symbol().size() >= 16 || request->base_qty() <= 0 ||
        request->qty_per_level() <= 0 || request->max_deviation_qty() <= 0 || request->band_step_ppm() == 0 ||
        request->band_levels() == 0 || request->band_levels() > 20 ||
        request->buy_signal_ppm() > 1'000'000 || request->sell_signal_ppm() > 1'000'000 ||
        request->confidence_low_ppm() > 1'000'000 || request->confidence_high_ppm() > 1'000'000 ||
        request->confidence_low_ppm() > request->confidence_high_ppm() || request->trading_day() <= 0 ||
        request->anchor_e4() <= 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid T0 strategy instance");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.command_id = hash_key("t0-command:" + std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.control.entity_id = allocate_scoped_id(static_cast<uint32_t>(request->account_id()),
                                                    "t0:" + request->idempotency_key(), 2);
    if (command.control.entity_id == 0) {
        return grpc::Status(grpc::StatusCode::RESOURCE_EXHAUSTED, "unable to allocate durable T0 instance id");
    }
    command.control.ctrl_id = command.command_id;
    command.control.acct_id = static_cast<uint32_t>(request->account_id());
    command.control.prod_id = request->product_id();
    command.control.entity = 2;
    command.control.action = 1;
    command.control.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    command.control.side = static_cast<uint8_t>(wire::Side::kBuy);
    command.control.total_qty = request->base_qty();
    command.control.price_lo = request->anchor_e4();
    command.control.price_hi = request->anchor_e4();
    command.control.params[0] = {2001, 4, 0, request->base_qty()};
    command.control.params[1] = {2002, 2, 0, static_cast<int64_t>(request->band_step_ppm())};
    command.control.params[2] = {2003, 4, 0, request->qty_per_level()};
    command.control.params[3] = {2004, 4, 0, request->max_deviation_qty()};
    command.control.params[4] = {2005, 1, 0, static_cast<int64_t>(request->band_levels())};
    command.control.params[5] = {2006, 2, 0, static_cast<int64_t>(request->confidence_low_ppm())};
    command.control.params[6] = {2007, 2, 0, static_cast<int64_t>(request->confidence_high_ppm())};
    command.control.params[7] = {2008, 1, 0, request->trading_day()};
    std::strncpy(command.control.symbol, request->symbol().c_str(), sizeof(command.control.symbol) - 1);
    CommandAck ack{};
    const int result = core_.submit_entity(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "T0 command rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

grpc::Status TradeManagerGrpcService::T0Action(grpc::ServerContext* context,
                                               const lumin::trading::v1::TradeT0ActionReq* request,
                                               lumin::trading::v1::TradeCommandAck* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > lumin::comm::kMaxInternalAccountId ||
        request->instance_id() == 0 || request->action() < 2 || request->action() > 5 ||
        request->price_limit_e4() < 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid T0 action");
    }
    const auto repository = core_.repository();
    TradeOrder instance{};
    if (!repository || !repository->get_order(request->instance_id(), instance) ||
        instance.acct_id != request->account_id() || instance.kind != OrderKind::kT0) {
        return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "T0 instance account ownership check failed");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" +
                                        std::to_string(request->instance_id()) + ":" + request->idempotency_key());
    command.command_id = hash_key("t0-action:" + std::to_string(request->account_id()) + ":" +
                                  std::to_string(request->instance_id()) + ":" + request->idempotency_key());
    command.control.ctrl_id = command.command_id;
    command.control.entity_id = request->instance_id();
    command.control.entity = 2;
    command.control.action = static_cast<uint8_t>(request->action());
    command.control.acct_id = static_cast<uint32_t>(request->account_id());
    command.control.price_lo = request->price_limit_e4();
    command.control.price_hi = request->price_limit_e4();
    CommandAck ack{};
    const int result = core_.submit_entity(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "T0 action rejected");
    return fill_response(ack, request->request_id(), digest(command.idempotency_hash), *response);
}

uint64_t TradeManagerGrpcService::hash_key(const std::string& value)
{
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char byte : value) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    return hash == 0 ? 1 : hash;
}

uint64_t TradeManagerGrpcService::allocate_scoped_id(uint32_t account_id,
                                                      const std::string& idempotency_key,
                                                      uint8_t id_namespace) const
{
    const auto now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    const uint16_t date_days = lumin::comm::date_days_from_epoch_ns(now);
    const auto repository = core_.repository();
    if (!repository) return 0;
    uint32_t sequence = 0;
    if (id_namespace == 0) return 0;
    // Ordinary and parent IDs share namespace 1 because both are stored in
    // trade_order.order_id and use the same account/date/sequence layout.
    // T0 uses namespace 2 and the bit-63-separated t0_instance_id layout.
    const std::string scoped_key = idempotency_key;
    if (repository->allocate_scoped_sequence(account_id, date_days, id_namespace, scoped_key, sequence) != 0 || sequence == 0) {
        return 0;
    }
    if (id_namespace == 2) {
        return lumin::comm::make_t0_instance_id(static_cast<uint16_t>(account_id), date_days, sequence);
    }
    return lumin::comm::make_cl_ord_id(static_cast<uint16_t>(account_id), date_days, sequence);
}

grpc::Status TradeManagerGrpcService::fill_response(const CommandAck& ack,
                                                    const std::string& request_id,
                                                    const std::string& idempotency_digest,
                                                    lumin::trading::v1::TradeCommandAck& response)
{
    response.set_command_id(ack.command_id);
    response.set_order_id(ack.order_id);
    response.set_parent_id(ack.parent_id);
    response.set_request_id(request_id);
    response.set_idempotency_key_digest(idempotency_digest);
    response.set_state(state_name(ack.state));
    response.set_duplicate(ack.duplicate != 0);
    response.set_error_code(static_cast<uint32_t>(ack.error_code));
    response.set_accepted_at_ns(ack.accepted_ts_ns);
    return grpc::Status::OK;
}

bool TradeManagerGrpcService::valid_side(lumin::trading::v1::Side side)
{
    return side == lumin::trading::v1::BUY || side == lumin::trading::v1::SELL;
}

TradeHistoryGrpcService::TradeHistoryGrpcService(std::shared_ptr<TradeRepository> repository, std::string auth_token)
    : repository_(std::move(repository)), auth_token_(std::move(auth_token))
{
}

bool TradeHistoryGrpcService::authorized(const grpc::ServerContext* context) const
{
    if (auth_token_.empty()) return true;
    if (context == nullptr) return false;
    const auto metadata = context->client_metadata();
    const auto it = metadata.find("x-lumin-service-token");
    if (it == metadata.end()) return false;
    return std::string(it->second.data(), it->second.size()) == auth_token_;
}

grpc::Status TradeHistoryGrpcService::GetOrders(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeOrderQuery* request,
    grpc::ServerWriter<lumin::trading::v1::TradeOrderRow>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || repository_ == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid order query");
    }
    if (request->limit() > 1000) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "order query limit exceeds 1000");
    }
    std::vector<TradeOrder> orders;
    const int result = repository_->list_orders(request->account_id(), request->parent_id(), request->limit(), orders);
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "trade history repository failed");
    for (const TradeOrder& order : orders) {
        if (context->IsCancelled()) return grpc::Status(grpc::StatusCode::CANCELLED, "request cancelled");
        lumin::trading::v1::TradeOrderRow row;
        row.set_order_id(order.order_id);
        row.set_parent_id(order.parent_id);
        row.set_client_order_id(order.client_order_id);
        row.set_cl_ord_id(order.cl_ord_id);
        row.set_account_id(order.acct_id);
        row.set_symbol(order.symbol);
        row.set_order_kind(static_cast<uint32_t>(order.kind));
        row.set_state(static_cast<uint32_t>(order.state));
        row.set_price_e4(order.price);
        row.set_quantity(order.qty);
        row.set_filled_quantity(order.filled_qty);
        row.set_average_fill_price_e4(order.avg_fill_price);
        row.set_version(order.version);
        row.set_updated_at_ns(order.updated_ts_ns);
        row.set_side(order.side);
        row.set_biz(order.biz);
        row.set_order_type(order.type);
        if (!writer->Write(row)) break;
    }
    return grpc::Status::OK;
}

grpc::Status TradeHistoryGrpcService::GetFills(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeFillQuery* request,
    grpc::ServerWriter<lumin::trading::v1::TradeFillRow>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || repository_ == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid fill query");
    }
    if (request->limit() > 1000) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "fill query limit exceeds 1000");
    }
    std::vector<TradeFill> fills;
    const int result = repository_->list_fills(request->account_id(), request->order_id(), request->limit(), fills);
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "trade history repository failed");
    for (const TradeFill& fill : fills) {
        if (context->IsCancelled()) return grpc::Status(grpc::StatusCode::CANCELLED, "request cancelled");
        lumin::trading::v1::TradeFillRow row;
        row.set_fill_id(fill.fill_id);
        row.set_event_id(fill.event_id);
        row.set_order_id(fill.order_id);
        row.set_cl_ord_id(fill.cl_ord_id);
        row.set_fill_no(fill.fill_no);
        row.set_account_id(fill.acct_id);
        row.set_symbol(fill.symbol);
        row.set_price_e4(fill.price);
        row.set_quantity(fill.qty);
        row.set_fee_e4(fill.fee);
        row.set_ts_ns(fill.ts_ns);
        if (!writer->Write(row)) break;
    }
    return grpc::Status::OK;
}

TradeAccountQueryGrpcService::TradeAccountQueryGrpcService(std::shared_ptr<TradeRepository> repository,
                                                           std::string auth_token)
    : repository_(std::move(repository)), auth_token_(std::move(auth_token))
{
}

bool TradeAccountQueryGrpcService::authorized(const grpc::ServerContext* context) const
{
    if (auth_token_.empty()) return true;
    if (context == nullptr) return false;
    const auto metadata = context->client_metadata();
    const auto it = metadata.find("x-lumin-service-token");
    return it != metadata.end() && std::string(it->second.data(), it->second.size()) == auth_token_;
}

grpc::Status TradeAccountQueryGrpcService::GetPositions(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeAccountQuery* request,
    grpc::ServerWriter<lumin::trading::v1::TradePositionRow>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || repository_ == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid account position query");
    }
    std::vector<TradePositionSnapshot> positions;
    const int result = repository_->list_positions(static_cast<uint32_t>(request->account_id()), 1000, positions);
    if (result == kTmErrNotFound) return grpc::Status(grpc::StatusCode::NOT_FOUND, "account snapshot not found");
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "account position query failed");
    for (const auto& position : positions) {
        if (context->IsCancelled()) return grpc::Status(grpc::StatusCode::CANCELLED, "request cancelled");
        lumin::trading::v1::TradePositionRow row;
        row.set_account_id(position.acct_id);
        row.set_symbol(position.symbol);
        row.set_quantity(position.quantity);
        row.set_available_quantity(position.available_quantity);
        row.set_average_cost_e4(position.average_cost_e4);
        row.set_mark_price_e4(position.mark_price_e4);
        row.set_market_value_e4(position.market_value_e4);
        row.set_pnl_e4(position.pnl_e4);
        row.set_as_of_ts_ns(position.as_of_ts_ns);
        if (!writer->Write(row)) break;
    }
    return grpc::Status::OK;
}

grpc::Status TradeAccountQueryGrpcService::GetFunds(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeAccountQuery* request,
    lumin::trading::v1::TradeFundsRow* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || response == nullptr || repository_ == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid account funds query");
    }
    TradeFundsSnapshot funds;
    const int result = repository_->get_funds(static_cast<uint32_t>(request->account_id()), funds);
    if (result == kTmErrNotFound) return grpc::Status(grpc::StatusCode::NOT_FOUND, "account funds snapshot not found");
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "account funds query failed");
    response->set_account_id(funds.acct_id);
    response->set_available_e4(funds.available_e4);
    response->set_frozen_e4(funds.frozen_e4);
    response->set_market_value_e4(funds.market_value_e4);
    response->set_total_asset_e4(funds.total_asset_e4);
    response->set_as_of_ts_ns(funds.as_of_ts_ns);
    return grpc::Status::OK;
}

grpc::Status TradeAccountQueryGrpcService::GetMarginDebt(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeAccountQuery* request,
    lumin::trading::v1::TradeMarginDebtRow* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || response == nullptr || repository_ == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid margin debt query");
    }
    TradeMarginDebtSnapshot debt;
    const int result = repository_->get_margin_debt(static_cast<uint32_t>(request->account_id()), debt);
    if (result == kTmErrNotFound) return grpc::Status(grpc::StatusCode::NOT_FOUND, "margin debt snapshot not found");
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "margin debt query failed");
    response->set_account_id(debt.acct_id);
    response->set_debt_balance_e4(debt.debt_balance_e4);
    response->set_interest_e4(debt.interest_e4);
    response->set_maintenance_ratio_ppm(debt.maintenance_ratio_ppm);
    response->set_as_of_ts_ns(debt.as_of_ts_ns);
    response->set_available(debt.available);
    return grpc::Status::OK;
}

TradeOperationalQueryGrpcService::TradeOperationalQueryGrpcService(
    std::shared_ptr<TradeRepository> repository,
    std::string auth_token)
    : repository_(std::move(repository)), auth_token_(std::move(auth_token))
{
}

bool TradeOperationalQueryGrpcService::authorized(const grpc::ServerContext* context) const
{
    if (auth_token_.empty()) return true;
    if (context == nullptr) return false;
    const auto metadata = context->client_metadata();
    const auto it = metadata.find("x-lumin-service-token");
    return it != metadata.end() && std::string(it->second.data(), it->second.size()) == auth_token_;
}

namespace {

uint32_t t0_status(OrderState state)
{
    switch (state) {
        case OrderState::kAcked:
        case OrderState::kPartFilled: return 2;  // RUNNING
        case OrderState::kFilled:
        case OrderState::kCancelled:
        case OrderState::kRejected:
        case OrderState::kExpired: return 4;    // FINISHED
        default: return 1;                       // LOADED
    }
}

void fill_t0_row(const TradeOrder& order, lumin::trading::v1::TradeT0Row& row)
{
    row.set_instance_id(order.order_id);
    row.set_account_id(order.acct_id);
    row.set_symbol(order.symbol);
    row.set_status(t0_status(order.state));
    row.set_base_qty(order.qty);
    row.set_buy_qty(order.side == static_cast<uint8_t>(wire::Side::kBuy) ? order.filled_qty : 0);
    row.set_sell_qty(order.side == static_cast<uint8_t>(wire::Side::kSell) ? order.filled_qty : 0);
    row.set_net_exposure(0);
    row.set_exposure_limit(order.qty);
    row.set_pnl_e4(0);
    row.set_return_ppm(0);
    row.set_signal_count(0);
    row.set_updated_at_ns(order.updated_ts_ns);
    // The command table currently stores the durable instance identity and
    // lifecycle projection. Detailed strategy parameters and signal/exposure
    // history are filled by the future T0 fact projector; do not infer them
    // from ordinary order/fill rows.
    row.set_start_time("09:30");
    row.set_end_time("14:50");
    row.set_forced_close_at("14:50");
}

void fill_order_row(const TradeOrder& order, lumin::trading::v1::TradeOrderRow& row)
{
    row.set_order_id(order.order_id);
    row.set_parent_id(order.parent_id);
    row.set_client_order_id(order.client_order_id);
    row.set_cl_ord_id(order.cl_ord_id);
    row.set_account_id(order.acct_id);
    row.set_symbol(order.symbol);
    row.set_order_kind(static_cast<uint32_t>(order.kind));
    row.set_state(static_cast<uint32_t>(order.state));
    row.set_price_e4(order.price);
    row.set_quantity(order.qty);
    row.set_filled_quantity(order.filled_qty);
    row.set_average_fill_price_e4(order.avg_fill_price);
    row.set_version(order.version);
    row.set_updated_at_ns(order.updated_ts_ns);
    row.set_side(order.side);
    row.set_biz(order.biz);
    row.set_order_type(order.type);
}

}  // namespace

grpc::Status TradeOperationalQueryGrpcService::GetT0Instances(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeT0Query* request,
    grpc::ServerWriter<lumin::trading::v1::TradeT0Row>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || repository_ == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid T0 query");
    }
    if (request->limit() > 1000) return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "T0 query limit exceeds 1000");
    std::vector<TradeOrder> orders;
    const int result = repository_->list_orders(request->account_id(), 0, request->limit(), orders);
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "T0 query repository failed");
    for (const TradeOrder& order : orders) {
        if (order.kind != OrderKind::kT0) continue;
        if (context->IsCancelled()) return grpc::Status(grpc::StatusCode::CANCELLED, "request cancelled");
        lumin::trading::v1::TradeT0Row row;
        fill_t0_row(order, row);
        if (!writer->Write(row)) break;
    }
    return grpc::Status::OK;
}

grpc::Status TradeOperationalQueryGrpcService::GetT0Detail(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeT0DetailQuery* request,
    lumin::trading::v1::TradeT0DetailRsp* response)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || response == nullptr || repository_ == nullptr ||
        request->instance_id() == 0 || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid T0 detail query");
    }
    TradeOrder instance{};
    if (!repository_->get_order(request->instance_id(), instance) || instance.kind != OrderKind::kT0 ||
        instance.acct_id != request->account_id()) {
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "T0 instance not found");
    }
    fill_t0_row(instance, *response->mutable_instance());
    std::vector<TradeOrder> orders;
    const int result = repository_->list_orders(request->account_id(), request->instance_id(), 1000, orders);
    if (result != 0) return grpc::Status(grpc::StatusCode::INTERNAL, "T0 detail repository failed");
    for (const TradeOrder& order : orders) {
        if (order.order_id == instance.order_id || order.parent_id != instance.order_id) continue;
        fill_order_row(order, *response->add_children());
    }
    return grpc::Status::OK;
}

grpc::Status TradeOperationalQueryGrpcService::GetRiskAlerts(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeAccountQuery* request,
    grpc::ServerWriter<lumin::trading::v1::TradeRiskAlertRow>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid risk alert query");
    }
    // Risk facts are not represented by the current trade-manager schema yet.
    // Returning UNIMPLEMENTED prevents the BFF from presenting its old local
    // seed as if it were an authoritative risk record.
    return grpc::Status(grpc::StatusCode::UNIMPLEMENTED, "risk alert fact store is not configured");
}

grpc::Status TradeOperationalQueryGrpcService::GetAuditLogs(
    grpc::ServerContext* context,
    const lumin::trading::v1::TradeAccountQuery* request,
    grpc::ServerWriter<lumin::trading::v1::TradeAuditLogRow>* writer)
{
    if (!authorized(context)) return grpc::Status(grpc::StatusCode::UNAUTHENTICATED, "service token required");
    if (context == nullptr || request == nullptr || writer == nullptr || request->account_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid audit query");
    }
    return grpc::Status(grpc::StatusCode::UNIMPLEMENTED, "audit fact store is not configured");
}

}  // namespace lumin::trade_manager
