#include "lumin/trade_manager/grpc_service.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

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
    if (value == "market_opponent") return static_cast<uint8_t>(wire::OrdType::kMarketOpponent);
    if (value == "market_own_best") return static_cast<uint8_t>(wire::OrdType::kMarketOwnBest);
    return static_cast<uint8_t>(wire::OrdType::kLimit);
}

uint8_t action_type(uint32_t action)
{
    return action <= 6 ? static_cast<uint8_t>(action) : 0;
}

}  // namespace

TradeManagerGrpcService::TradeManagerGrpcService(TradeManagerCore& core) : core_(core) {}

grpc::Status TradeManagerGrpcService::PlaceOrder(grpc::ServerContext* context,
                                                 const lumin::trading::v1::TradePlaceOrderReq* request,
                                                 lumin::trading::v1::TradeCommandAck* response)
{
    (void)context;
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > std::numeric_limits<uint32_t>::max() ||
        request->symbol().empty() || request->quantity() <= 0 || !valid_side(request->side())) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid trade order");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeOrderCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.acct_id = static_cast<uint32_t>(request->account_id());
    command.prod_id = request->product_id();
    std::strncpy(command.symbol, request->symbol().c_str(), sizeof(command.symbol) - 1);
    command.side = request->side() == lumin::trading::v1::SELL ? static_cast<uint8_t>(wire::Side::kSell)
                                                                : static_cast<uint8_t>(wire::Side::kBuy);
    command.type = order_type(request->order_type());
    command.biz = static_cast<uint8_t>(wire::Biz::kSpot);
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
    (void)context;
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->client_order_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "client_order_id and idempotency_key are required");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeCancelCommand command{};
    command.order_id = request->order_id();
    command.client_order_id = request->client_order_id();
    command.cl_ord_id = request->cl_ord_id();
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(request->idempotency_key());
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
    (void)context;
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->account_id() == 0 || request->account_id() > std::numeric_limits<uint32_t>::max() ||
        request->symbol().empty() || request->target_qty() <= 0 || request->time_end_ns() <= request->time_start_ns() ||
        !valid_side(request->side())) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent order");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->account_id()) + ":" + request->idempotency_key());
    command.control.acct_id = static_cast<uint32_t>(request->account_id());
    command.control.prod_id = request->product_id();
    command.control.entity = 1;
    command.control.action = 1;
    command.control.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    command.control.side = request->side() == lumin::trading::v1::SELL ? static_cast<uint8_t>(wire::Side::kSell)
                                                                        : static_cast<uint8_t>(wire::Side::kBuy);
    command.control.algo = static_cast<uint8_t>(request->algo());
    command.control.total_qty = request->target_qty();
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
    (void)context;
    if (request == nullptr || response == nullptr || request->idempotency_key().empty() ||
        request->parent_id() == 0 || action_type(request->action()) == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent action");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    wire::TradeEntityCommand command{};
    command.request_id = hash_key(request->request_id());
    command.idempotency_hash = hash_key(std::to_string(request->parent_id()) + ":" + request->idempotency_key());
    command.control.entity_id = request->parent_id();
    command.control.entity = 1;
    command.control.action = action_type(request->action());
    command.control.total_qty = request->remaining_qty();
    command.control.price_lo = request->price_limit_e4();
    command.control.price_hi = request->price_limit_e4();
    CommandAck ack{};
    const int result = core_.submit_entity(command, ack);
    if (result != 0) return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "parent action rejected");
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

}  // namespace lumin::trade_manager
