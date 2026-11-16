#include "gateway/trade_gateway/grpc_service.h"

#include <chrono>
#include <cstdio>
#include <string>

namespace lumin::gw {
namespace {

void log_rpc(const char* method, const std::string& detail)
{
    std::fprintf(stderr, "trade-gateway: grpc %s %s\n", method, detail.c_str());
    std::fflush(stderr);
}

const char* status_name(lumin::trade_gateway::OrderStatus status)
{
    using lumin::trade_gateway::OrderStatus;
    switch (status) {
        case OrderStatus::kUnreported: return "pending";
        case OrderStatus::kReported: return "submitted";
        case OrderStatus::kFilled: return "filled";
        case OrderStatus::kPartFilled: return "partial";
        case OrderStatus::kPartFilledCancel: return "cancelled";
        case OrderStatus::kCancelled: return "cancelled";
        case OrderStatus::kRejected: return "rejected";
        case OrderStatus::kCancelRejected: return "rejected";
    }
    return "rejected";
}

}  // namespace

grpc::Status TradeGatewayGrpcService::PlaceOrder(grpc::ServerContext* context,
                                                 const lumin::trading::v1::PlaceOrderReq* request,
                                                 lumin::trading::v1::PlaceOrderRsp* response)
{
    (void)context;
    if (request == nullptr || response == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing request");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return place_order(*request, *response);
}

grpc::Status TradeGatewayGrpcService::place_order(const lumin::trading::v1::PlaceOrderReq& request,
                                                  lumin::trading::v1::PlaceOrderRsp& response)
{
    lumin::trade_gateway::OrderRequest order;
    try {
        order.request_id = request.request_id().empty() ? 0 : std::stoull(request.request_id());
    } catch (const std::exception&) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "request_id must be numeric");
    }
    order.idempotency_key = request.idempotency_key();
    order.account_id = request.account_id();
    order.symbol = request.symbol();
    order.side = request.side() == lumin::trading::v1::SELL ? lumin::trade_gateway::Side::kSell
                                                             : lumin::trade_gateway::Side::kBuy;
    order.price_e4 = request.price_e4();
    order.quantity = request.quantity();

    if (order.idempotency_key.empty()) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "idempotency_key is required");
    }
    const uint64_t cl_ord_id = core_.place(order);
    if (cl_ord_id == 0) {
        return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "gateway persistence is unavailable");
    }
    const auto* stored = core_.find(cl_ord_id);
    if (stored == nullptr) {
        return grpc::Status(grpc::StatusCode::INTERNAL, "order disappeared after placement");
    }
    response.set_accepted(stored->status != lumin::trade_gateway::OrderStatus::kRejected);
    response.set_cl_ord_id(cl_ord_id);
    response.set_status(status_name(stored->status));
    response.set_error_code(stored->status == lumin::trade_gateway::OrderStatus::kRejected ? 10001 : 0);
    response.set_error_message(stored->status == lumin::trade_gateway::OrderStatus::kRejected ? "gateway risk rejected" : "");
    response.set_created_at_ms(static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count()));
    response.set_filled_qty(stored->cum_qty);
    response.set_avg_price_e4(stored->avg_price_e4);
    log_rpc("PlaceOrder", "cl_ord_id=" + std::to_string(cl_ord_id) +
                              " status=" + status_name(stored->status));
    return grpc::Status::OK;
}

grpc::Status TradeGatewayGrpcService::CancelOrder(grpc::ServerContext* context,
                                                  const lumin::trading::v1::CancelReq* request,
                                                  lumin::trading::v1::CancelRsp* response)
{
    (void)context;
    if (request == nullptr || response == nullptr || request->cl_ord_id() == 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "cl_ord_id is required");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const bool accepted = core_.cancel(request->cl_ord_id());
    response->set_accepted(accepted);
    response->set_cancelled(accepted ? 1 : 0);
    response->set_error_code(accepted ? 0 : 20002);
    response->set_error_message(accepted ? "" : "order cannot be cancelled");
    log_rpc("CancelOrder", "cl_ord_id=" + std::to_string(request->cl_ord_id()) +
                              " accepted=" + (accepted ? "true" : "false"));
    return grpc::Status::OK;
}

grpc::Status TradeGatewayGrpcService::CancelBatch(grpc::ServerContext* context,
                                                  const lumin::trading::v1::CancelBatchReq* request,
                                                  lumin::trading::v1::CancelRsp* response)
{
    (void)context;
    if (request == nullptr || response == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing request");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t cancelled = 0;
    for (const uint64_t id : request->cl_ord_ids()) {
        if (core_.cancel(id)) ++cancelled;
    }
    const auto requested = static_cast<uint32_t>(request->cl_ord_ids_size());
    response->set_accepted(cancelled == requested);
    response->set_cancelled(cancelled);
    response->set_error_code(cancelled == requested ? 0 : 20002);
    response->set_error_message(cancelled == requested ? "" : "one or more orders cannot be cancelled");
    log_rpc("CancelBatch", "requested=" + std::to_string(requested) +
                              " cancelled=" + std::to_string(cancelled));
    return grpc::Status::OK;
}

}  // namespace lumin::gw
