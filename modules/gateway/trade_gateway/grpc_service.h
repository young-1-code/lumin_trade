#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <utility>

#include <grpcpp/grpcpp.h>

#include "comm/wire/engine_gateway_msgs.h"
#include "trade_gateway/core/core.hpp"
#include "trading.grpc.pb.h"

namespace lumin::gw {

// Unary write-side adapter used by trade-backend. Normal orders use the
// GatewayCore path; parent-order RPCs forward EntityCtrl to strategy_engine.
class TradeGatewayGrpcService final : public lumin::trading::v1::OrderService::Service,
                                      public lumin::trading::v1::ParentOrderService::Service {
 public:
    using ReportSink = std::function<int(const wire::ExecutionReport&)>;
    using EntityControlSink = std::function<int(const wire::EntityCtrl&)>;

    explicit TradeGatewayGrpcService(lumin::trade_gateway::GatewayCore& core,
                                     ReportSink report_sink = {},
                                     EntityControlSink control_sink = {})
        : core_(core), report_sink_(std::move(report_sink)), control_sink_(std::move(control_sink)) {}

    grpc::Status PlaceOrder(grpc::ServerContext* context,
                            const lumin::trading::v1::PlaceOrderReq* request,
                            lumin::trading::v1::PlaceOrderRsp* response) override;
    grpc::Status CancelOrder(grpc::ServerContext* context,
                             const lumin::trading::v1::CancelReq* request,
                             lumin::trading::v1::CancelRsp* response) override;
    grpc::Status CancelBatch(grpc::ServerContext* context,
                             const lumin::trading::v1::CancelBatchReq* request,
                             lumin::trading::v1::CancelRsp* response) override;

    grpc::Status CreateParent(grpc::ServerContext* context,
                              const lumin::trading::v1::CreateParentReq* request,
                              lumin::trading::v1::CreateParentRsp* response) override;
    grpc::Status Action(grpc::ServerContext* context,
                        const lumin::trading::v1::ParentActionReq* request,
                        lumin::trading::v1::ActionRsp* response) override;

 private:
    grpc::Status place_order(const lumin::trading::v1::PlaceOrderReq& request,
                             lumin::trading::v1::PlaceOrderRsp& response);
    grpc::Status publish_new_reports();
    static std::string parent_idempotency_key(uint64_t account_id, const std::string& key);
    static std::string parent_action_idempotency_key(uint64_t account_id, uint64_t parent_id,
                                                     const std::string& key);
    static wire::ExecutionReport to_wire_report(const lumin::trade_gateway::ExecutionReport& report,
                                                const lumin::trade_gateway::Order& order);

    lumin::trade_gateway::GatewayCore& core_;
    ReportSink report_sink_;
    EntityControlSink control_sink_;
    std::size_t published_report_count_{0};
    uint64_t next_parent_id_{1};
    uint64_t next_control_id_{1};
    std::unordered_map<std::string, uint64_t> parent_idempotency_;
    std::unordered_map<uint64_t, uint32_t> parent_accounts_;
    std::unordered_map<std::string, uint64_t> parent_action_idempotency_;
    std::mutex mutex_;
};

}  // namespace lumin::gw
