#pragma once

#include <mutex>

#include <grpcpp/grpcpp.h>

#include "trade_gateway/core/core.hpp"
#include "trading.grpc.pb.h"

namespace lumin::gw {

// Unary write-side adapter used by trade-backend. The first MVP exposes
// normal orders and cancellations; parent-order RPCs remain on the strategy
// control path until GatewayCore gains the parent reservation model.
class TradeGatewayGrpcService final : public lumin::trading::v1::OrderService::Service {
 public:
    explicit TradeGatewayGrpcService(lumin::trade_gateway::GatewayCore& core) : core_(core) {}

    grpc::Status PlaceOrder(grpc::ServerContext* context,
                            const lumin::trading::v1::PlaceOrderReq* request,
                            lumin::trading::v1::PlaceOrderRsp* response) override;
    grpc::Status CancelOrder(grpc::ServerContext* context,
                             const lumin::trading::v1::CancelReq* request,
                             lumin::trading::v1::CancelRsp* response) override;
    grpc::Status CancelBatch(grpc::ServerContext* context,
                             const lumin::trading::v1::CancelBatchReq* request,
                             lumin::trading::v1::CancelRsp* response) override;

 private:
    grpc::Status place_order(const lumin::trading::v1::PlaceOrderReq& request,
                             lumin::trading::v1::PlaceOrderRsp& response);

    lumin::trade_gateway::GatewayCore& core_;
    std::mutex mutex_;
};

}  // namespace lumin::gw
