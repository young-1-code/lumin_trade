#pragma once

#include <cstddef>
#include <functional>
#include <mutex>
#include <utility>

#include <grpcpp/grpcpp.h>

#include "comm/wire/engine_gateway_msgs.h"
#include "trade_gateway/core/core.hpp"
#include "trading.grpc.pb.h"

namespace lumin::gw {

// Unary write-side adapter used by trade-backend. The first MVP exposes
// normal orders and cancellations; parent-order RPCs remain on the strategy
// control path until GatewayCore gains the parent reservation model.
class TradeGatewayGrpcService final : public lumin::trading::v1::OrderService::Service {
 public:
    using ReportSink = std::function<int(const wire::ExecutionReport&)>;

    explicit TradeGatewayGrpcService(lumin::trade_gateway::GatewayCore& core, ReportSink report_sink = {})
        : core_(core), report_sink_(std::move(report_sink)) {}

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
    grpc::Status publish_new_reports();
    static wire::ExecutionReport to_wire_report(const lumin::trade_gateway::ExecutionReport& report,
                                                const lumin::trade_gateway::Order& order);

    lumin::trade_gateway::GatewayCore& core_;
    ReportSink report_sink_;
    std::size_t published_report_count_{0};
    std::mutex mutex_;
};

}  // namespace lumin::gw
