#include "gateway/trade_gateway/grpc_service.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

#include <flux/log.hpp>
#include <flux/macros.hpp>

#include "comm/codec/time.h"

namespace lumin::gw {
namespace {

void log_rpc(const char* method, const std::string& detail)
{
    auto& logger = flux::get("trade-gateway.grpc");
    FLUX_INFO(logger, "{} {}", method, detail);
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

const char* report_type_name(lumin::trade_gateway::ReportType type)
{
    using lumin::trade_gateway::ReportType;
    switch (type) {
        case ReportType::kAck: return "ack";
        case ReportType::kFill: return "fill";
        case ReportType::kCancelled: return "cancelled";
        case ReportType::kCancelRejected: return "cancel_rejected";
        case ReportType::kReject: return "rejected";
    }
    return "unknown";
}

}  // namespace

grpc::Status TradeGatewayGrpcService::CreateParent(grpc::ServerContext* context,
                                                   const lumin::trading::v1::CreateParentReq* request,
                                                   lumin::trading::v1::CreateParentRsp* response)
{
    (void)context;
    if (request == nullptr || response == nullptr) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "missing request");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!control_sink_) {
        return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "strategy control channel is unavailable");
    }
    if (request->idempotency_key().empty() || request->account_id() == 0 ||
        request->account_id() > std::numeric_limits<uint32_t>::max() || request->symbol().empty() ||
        request->target_qty() <= 0 || request->time_end_ns() <= request->time_start_ns() ||
        (request->side() != lumin::trading::v1::BUY && request->side() != lumin::trading::v1::SELL) ||
        (request->algo() != "twap" && request->algo() != "pov")) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent order");
    }
    const auto idempotency_key = parent_idempotency_key(request->account_id(), request->idempotency_key());
    const auto existing = parent_idempotency_.find(idempotency_key);
    if (existing != parent_idempotency_.end()) {
        response->set_accepted(true);
        response->set_parent_id(existing->second);
        return grpc::Status::OK;
    }

    const uint64_t parent_id = next_parent_id_++;
    wire::EntityCtrl control{};
    control.ctrl_id = next_control_id_++;
    control.entity_id = parent_id;
    control.acct_id = static_cast<uint32_t>(request->account_id());
    std::strncpy(control.symbol, request->symbol().c_str(), sizeof(control.symbol) - 1);
    control.entity = 1;
    control.action = 1;  // create
    control.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    control.side = request->side() == lumin::trading::v1::SELL ? static_cast<uint8_t>(wire::Side::kSell)
                                                                : static_cast<uint8_t>(wire::Side::kBuy);
    control.algo = request->algo() == "pov" ? 2 : 1;
    control.total_qty = request->target_qty();
    control.price_lo = request->price_limit_e4();
    control.price_hi = request->price_limit_e4();
    control.time_start_ns = request->time_start_ns();
    control.time_end_ns = request->time_end_ns();
    if (control_sink_(control) != 0) {
        return grpc::Status(grpc::StatusCode::UNAVAILABLE, "strategy control channel is unavailable");
    }
    parent_idempotency_[idempotency_key] = parent_id;
    parent_accounts_[parent_id] = control.acct_id;
    response->set_accepted(true);
    response->set_parent_id(parent_id);
    log_rpc("CreateParent", "parent_id=" + std::to_string(parent_id));
    return grpc::Status::OK;
}

std::string TradeGatewayGrpcService::parent_idempotency_key(uint64_t account_id, const std::string& key)
{
    // Idempotency keys are supplied by clients and may be reused safely by
    // different accounts. Keep the account namespace outside the client key.
    return std::to_string(account_id) + ":" + key;
}

std::string TradeGatewayGrpcService::parent_action_idempotency_key(uint64_t account_id, uint64_t parent_id,
                                                                    const std::string& key)
{
    return std::to_string(account_id) + ":" + std::to_string(parent_id) + ":" + key;
}

grpc::Status TradeGatewayGrpcService::Action(grpc::ServerContext* context,
                                             const lumin::trading::v1::ParentActionReq* request,
                                             lumin::trading::v1::ActionRsp* response)
{
    (void)context;
    if (request == nullptr || response == nullptr || request->parent_id() == 0 || request->action().empty() ||
        request->account_id() == 0 || request->account_id() > std::numeric_limits<uint32_t>::max() ||
        request->idempotency_key().empty()) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "invalid parent action");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!control_sink_) {
        return grpc::Status(grpc::StatusCode::FAILED_PRECONDITION, "strategy control channel is unavailable");
    }
    const auto owner = parent_accounts_.find(request->parent_id());
    if (owner == parent_accounts_.end()) {
        return grpc::Status(grpc::StatusCode::NOT_FOUND, "parent order not found");
    }
    const uint32_t account_id = static_cast<uint32_t>(request->account_id());
    if (owner->second != account_id) {
        return grpc::Status(grpc::StatusCode::PERMISSION_DENIED, "parent order account mismatch");
    }
    uint8_t action = 0;
    if (request->action() == "start") action = 2;
    else if (request->action() == "pause") action = 3;
    else if (request->action() == "resume") action = 4;
    else if (request->action() == "stop") action = 5;
    else if (request->action() == "amend") action = 6;
    else return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "unknown parent action");
    if (action == 6 && request->remaining_qty() <= 0) {
        return grpc::Status(grpc::StatusCode::INVALID_ARGUMENT, "remaining_qty is required for amend");
    }

    const auto action_key = parent_action_idempotency_key(account_id, request->parent_id(),
                                                          request->idempotency_key());
    if (parent_action_idempotency_.find(action_key) != parent_action_idempotency_.end()) {
        response->set_accepted(true);
        return grpc::Status::OK;
    }

    wire::EntityCtrl control{};
    control.ctrl_id = next_control_id_++;
    control.entity_id = request->parent_id();
    control.entity = 1;
    control.action = action;
    if (action == 6) {
        control.total_qty = request->remaining_qty();
        control.price_lo = request->price_limit_e4();
        control.price_hi = request->price_limit_e4();
    }
    if (control_sink_(control) != 0) {
        return grpc::Status(grpc::StatusCode::UNAVAILABLE, "strategy control channel is unavailable");
    }
    parent_action_idempotency_[action_key] = control.ctrl_id;
    response->set_accepted(true);
    log_rpc("ParentAction", "parent_id=" + std::to_string(request->parent_id()) +
                              " action=" + request->action());
    return grpc::Status::OK;
}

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
    const grpc::Status report_status = publish_new_reports();
    if (!report_status.ok()) {
        return report_status;
    }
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
    const grpc::Status report_status = publish_new_reports();
    if (!report_status.ok()) {
        return report_status;
    }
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
    const grpc::Status report_status = publish_new_reports();
    if (!report_status.ok()) {
        return report_status;
    }
    log_rpc("CancelBatch", "requested=" + std::to_string(requested) +
                              " cancelled=" + std::to_string(cancelled));
    return grpc::Status::OK;
}

wire::ExecutionReport TradeGatewayGrpcService::to_wire_report(
    const lumin::trade_gateway::ExecutionReport& report, const lumin::trade_gateway::Order& order)
{
    wire::ExecutionReport result{};
    // 普通订单没有引擎分配的子单引用；两处都使用网关委托号，保证
    // reports/fanout 的消费者可以用同一个键回查订单。
    result.client_order_id = report.cl_ord_id;
    result.cl_ord_id = report.cl_ord_id;
    result.parent_id = 0;
    result.report_seq = report.report_seq;
    std::strncpy(result.symbol, order.request.symbol.c_str(), sizeof(result.symbol) - 1);
    result.acct_id = static_cast<uint32_t>(order.request.account_id);
    result.prod_id = 0;
    switch (report.type) {
        case lumin::trade_gateway::ReportType::kAck:
            result.rpt_type = static_cast<uint8_t>(wire::RptType::kAck);
            break;
        case lumin::trade_gateway::ReportType::kFill:
            result.rpt_type = static_cast<uint8_t>(wire::RptType::kFill);
            break;
        case lumin::trade_gateway::ReportType::kCancelled:
            result.rpt_type = static_cast<uint8_t>(wire::RptType::kCancelled);
            break;
        case lumin::trade_gateway::ReportType::kCancelRejected:
            result.rpt_type = static_cast<uint8_t>(wire::RptType::kCancelRejected);
            break;
        case lumin::trade_gateway::ReportType::kReject:
            result.rpt_type = static_cast<uint8_t>(wire::RptType::kRejected);
            break;
    }
    result.biz = static_cast<uint8_t>(wire::Biz::kSpot);
    result.side = static_cast<uint8_t>(order.request.side == lumin::trade_gateway::Side::kSell
                                           ? wire::Side::kSell
                                           : wire::Side::kBuy);
    result.reject_source = 0;
    result.err_code = report.error_code;
    result.price = report.price_e4;
    result.qty = report.quantity;
    result.filled_qty = report.type == lumin::trade_gateway::ReportType::kAck ? 0 : order.cum_qty;
    result.avg_fill_price = report.type == lumin::trade_gateway::ReportType::kAck ? 0 : order.avg_price_e4;
    result.fill_no = report.type == lumin::trade_gateway::ReportType::kFill ? report.report_seq : 0;
    result.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
    result.exch_ts_ns = 0;
    return result;
}

grpc::Status TradeGatewayGrpcService::publish_new_reports()
{
    const auto& reports = core_.reports();
    if (published_report_count_ >= reports.size()) {
        return grpc::Status::OK;
    }
    if (!report_sink_) {
        // 允许业务库单测复用该 service 而不要求通道平面；主进程总是注入 sink。
        published_report_count_ = reports.size();
        return grpc::Status::OK;
    }
    while (published_report_count_ < reports.size()) {
        const auto& report = reports[published_report_count_];
        const auto* order = core_.find(report.cl_ord_id);
        if (order == nullptr) {
            return grpc::Status(grpc::StatusCode::INTERNAL, "report order disappeared");
        }
        const wire::ExecutionReport wire_report = to_wire_report(report, *order);
        const int result = report_sink_(wire_report);
        if (result != 0) {
            return grpc::Status(grpc::StatusCode::UNAVAILABLE,
                                "gateway report channel is unavailable");
        }
        log_rpc("report", "queued type=" + std::string(report_type_name(report.type)) +
                              " cl_ord_id=" + std::to_string(report.cl_ord_id) +
                              " report_seq=" + std::to_string(report.report_seq));
        ++published_report_count_;
    }
    return grpc::Status::OK;
}

}  // namespace lumin::gw
