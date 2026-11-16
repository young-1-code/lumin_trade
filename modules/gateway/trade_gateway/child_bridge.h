#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "comm/codec/time.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "gateway/trade_gateway/trade_gw_app.h"
#include "trade_gateway/core/core.hpp"

namespace lumin::gw {

// Minimal business bridge for strategy-engine child orders. The channel plane
// owns only wire framing; this adapter maps the child message into GatewayCore,
// then projects Mock/Paper adapter reports back to reports and fanout through
// TradeGwApp's existing external-report queue.
class ChildOrderBridge final {
 public:
    ChildOrderBridge(TradeGwApp& app, lumin::trade_gateway::GatewayCore& core) : app_(app), core_(core) {}

    int on_child_order(const wire::ChildOrderMsg& child)
    {
        if (child.client_order_id == 0 || child.acct_id == 0 || child.qty <= 0 || child.price <= 0 ||
            child.symbol[0] == '\0') {
            return comm::kErrInvalidSubscription;
        }
        // The engine may retry a child frame after a transport timeout. The
        // business core is idempotent, but do not emit a second wire report
        // for an already bound child reference.
        if (child_to_gateway_.find(child.client_order_id) != child_to_gateway_.end()) return 0;
        lumin::trade_gateway::OrderRequest request;
        request.request_id = child.client_order_id;
        request.idempotency_key = "engine:" + std::to_string(child.parent_id) + ":" +
                                  std::to_string(child.client_order_id);
        request.account_id = child.acct_id;
        request.symbol.assign(child.symbol, strnlen(child.symbol, sizeof(child.symbol)));
        request.side = child.side == static_cast<uint8_t>(wire::Side::kSell)
                           ? lumin::trade_gateway::Side::kSell
                           : lumin::trade_gateway::Side::kBuy;
        request.price_e4 = child.price;
        request.quantity = child.qty;

        const std::size_t report_cursor = core_.reports().size();
        const uint64_t gateway_id = core_.place(request);
        if (gateway_id == 0) return comm::kErrChannelUnavailable;
        bindings_[gateway_id] = Binding{child.parent_id, child.client_order_id, child.prod_id,
                                        static_cast<uint8_t>(child.biz), static_cast<uint8_t>(child.side)};
        child_to_gateway_[child.client_order_id] = gateway_id;

        const auto* order = core_.find(gateway_id);
        if (order == nullptr) return comm::kErrChannelUnavailable;
        if (order->status == lumin::trade_gateway::OrderStatus::kRejected && core_.reports().size() == report_cursor) {
            wire::ExecutionReport rejected = base_report(child, gateway_id);
            rejected.rpt_type = static_cast<uint8_t>(wire::RptType::kRiskRejected);
            rejected.reject_source = 1;
            rejected.err_code = 10001;
            rejected.report_seq = allocate_report_seq();
            if (rejected.report_seq == 0) return comm::kErrChannelUnavailable;
            rejected.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
            return app_.enqueue_external_report(rejected);
        }
        return drain_reports(report_cursor);
    }

    int on_child_cancel(const wire::ChildCancelMsg& child)
    {
        const auto it = child_to_gateway_.find(child.client_order_id);
        if (it == child_to_gateway_.end()) return enqueue_cancel_rejected(child, 0);
        const std::size_t report_cursor = core_.reports().size();
        if (!core_.cancel(it->second)) return enqueue_cancel_rejected(child, it->second);
        return drain_reports(report_cursor);
    }

 private:
    struct Binding {
        uint64_t parent_id;
        uint64_t client_order_id;
        uint32_t prod_id;
        uint8_t biz;
        uint8_t side;
    };

    static wire::ExecutionReport base_report(const wire::ChildOrderMsg& child, uint64_t gateway_id)
    {
        wire::ExecutionReport result{};
        result.client_order_id = child.client_order_id;
        result.cl_ord_id = gateway_id;
        result.parent_id = child.parent_id;
        std::memcpy(result.symbol, child.symbol, sizeof(result.symbol));
        result.acct_id = child.acct_id;
        result.prod_id = child.prod_id;
        result.biz = child.biz;
        result.side = child.side;
        result.price = child.price;
        result.qty = child.qty;
        return result;
    }

    uint64_t allocate_report_seq()
    {
        // GatewayCore persists the reservation, so adapter reports cannot
        // reuse a sequence after a synthetic gateway-side report.
        return core_.allocate_report_seq();
    }

    int enqueue_cancel_rejected(const wire::ChildCancelMsg& child, uint64_t gateway_id)
    {
        wire::ExecutionReport rejected{};
        rejected.client_order_id = child.client_order_id;
        rejected.cl_ord_id = gateway_id;
        rejected.parent_id = child.parent_id;
        rejected.rpt_type = static_cast<uint8_t>(wire::RptType::kCancelRejected);
        rejected.reject_source = 1;
        rejected.err_code = 20002;
        rejected.report_seq = allocate_report_seq();
        if (rejected.report_seq == 0) return comm::kErrChannelUnavailable;

        const auto binding_it = gateway_id == 0 ? bindings_.end() : bindings_.find(gateway_id);
        if (binding_it != bindings_.end()) {
            rejected.prod_id = binding_it->second.prod_id;
            rejected.biz = binding_it->second.biz;
            rejected.side = binding_it->second.side;
            rejected.parent_id = binding_it->second.parent_id;
            const auto* order = core_.find(gateway_id);
            if (order != nullptr) {
                std::strncpy(rejected.symbol, order->request.symbol.c_str(), sizeof(rejected.symbol) - 1);
                rejected.acct_id = static_cast<uint32_t>(order->request.account_id);
                rejected.price = order->request.price_e4;
                rejected.qty = order->request.quantity;
                rejected.filled_qty = order->cum_qty;
                rejected.avg_fill_price = order->avg_price_e4;
            }
        }
        rejected.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
        return app_.enqueue_external_report(rejected);
    }

    int drain_reports(std::size_t cursor)
    {
        const auto& reports = core_.reports();
        for (std::size_t i = cursor; i < reports.size(); ++i) {
            const auto& report = reports[i];
            const auto binding_it = bindings_.find(report.cl_ord_id);
            const auto* order = core_.find(report.cl_ord_id);
            if (binding_it == bindings_.end() || order == nullptr) return comm::kErrChannelUnavailable;
            uint64_t report_seq = report.report_seq;
            if (report_seq == 0) {
                report_seq = allocate_report_seq();
                if (report_seq == 0) return comm::kErrChannelUnavailable;
            }
            if (published_.find(report_seq) != published_.end()) continue;
            wire::ExecutionReport output{};
            output.client_order_id = binding_it->second.client_order_id;
            output.cl_ord_id = report.cl_ord_id;
            output.parent_id = binding_it->second.parent_id;
            std::strncpy(output.symbol, order->request.symbol.c_str(), sizeof(output.symbol) - 1);
            output.acct_id = static_cast<uint32_t>(order->request.account_id);
            output.prod_id = binding_it->second.prod_id;
            output.biz = binding_it->second.biz;
            output.side = binding_it->second.side;
            output.report_seq = report_seq;
            output.price = report.price_e4;
            output.qty = report.quantity;
            // GatewayCore stores the latest snapshot, so a synchronous ACK
            // followed by a Fill may already see the final Filled state.
            const bool has_fill = report.type == lumin::trade_gateway::ReportType::kFill ||
                                  report.type == lumin::trade_gateway::ReportType::kCancelled ||
                                  report.type == lumin::trade_gateway::ReportType::kCancelRejected;
            output.filled_qty = has_fill ? order->cum_qty : 0;
            output.avg_fill_price = has_fill ? order->avg_price_e4 : 0;
            output.err_code = report.error_code;
            output.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
            switch (report.type) {
                case lumin::trade_gateway::ReportType::kAck:
                    output.rpt_type = static_cast<uint8_t>(wire::RptType::kAck);
                    break;
                case lumin::trade_gateway::ReportType::kFill:
                    output.rpt_type = static_cast<uint8_t>(wire::RptType::kFill);
                    output.fill_no = report_seq;
                    break;
                case lumin::trade_gateway::ReportType::kCancelled:
                    output.rpt_type = static_cast<uint8_t>(wire::RptType::kCancelled);
                    break;
                case lumin::trade_gateway::ReportType::kCancelRejected:
                    output.rpt_type = static_cast<uint8_t>(wire::RptType::kCancelRejected);
                    break;
                case lumin::trade_gateway::ReportType::kReject:
                    output.rpt_type = static_cast<uint8_t>(wire::RptType::kRejected);
                    break;
            }
            const int result = app_.enqueue_external_report(output);
            if (result != 0) return result;
            published_.insert(report_seq);
        }
        return 0;
    }

    TradeGwApp& app_;
    lumin::trade_gateway::GatewayCore& core_;
    std::unordered_map<uint64_t, Binding> bindings_;
    std::unordered_map<uint64_t, uint64_t> child_to_gateway_;
    std::unordered_set<uint64_t> published_;
};

}  // namespace lumin::gw
