#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "comm/codec/time.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "gateway/trade_gateway/trade_gw_app.h"
#include "gateway/trade_gateway/reservation_ledger.h"
#include "trade_gateway/core/core.hpp"

namespace lumin::gw {

// Minimal business bridge for strategy-engine child orders. The channel plane
// owns only wire framing; this adapter maps the child message into GatewayCore,
// then projects Mock/Paper adapter reports back to reports and fanout through
// TradeGwApp's existing external-report queue.
class ChildOrderBridge final {
 public:
    ChildOrderBridge(TradeGwApp& app, lumin::trade_gateway::GatewayCore& core,
                     ReservationLedger* reservations = nullptr)
        : app_(app), core_(core), reservations_(reservations)
    {}

    int on_child_order(const wire::ChildOrderMsg& child)
    {
        if (child.client_order_id == 0 || child.acct_id == 0 || child.qty <= 0 || child.price <= 0 ||
            child.symbol[0] == '\0' ||
            (child.side != static_cast<uint8_t>(wire::Side::kBuy) &&
             child.side != static_cast<uint8_t>(wire::Side::kSell))) {
            return comm::kErrInvalidSubscription;
        }
        // The engine may retry a child frame after a transport timeout or a
        // gateway restart. Resolve the durable core idempotency record before
        // touching the reservation ledger: consuming the reservation first
        // would reject a legitimate retry after the original order was
        // already committed.
        const std::string idempotency_key = "engine:" + std::to_string(child.parent_id) + ":" +
                                            std::to_string(child.client_order_id);
        if (child_to_gateway_.find(child.client_order_id) != child_to_gateway_.end()) return 0;
        const uint64_t existing_gateway_id = core_.idempotent_result(child.acct_id, idempotency_key);
        if (existing_gateway_id != 0) {
            const auto* existing_order = core_.find(existing_gateway_id);
            if (existing_order == nullptr) return comm::kErrChannelUnavailable;
            bindings_[existing_gateway_id] = Binding{child.parent_id, child.client_order_id, child.prod_id,
                                                     static_cast<uint8_t>(child.biz), static_cast<uint8_t>(child.side)};
            child_to_gateway_[child.client_order_id] = existing_gateway_id;
            return 0;
        }
        lumin::trade_gateway::OrderRequest request;
        request.request_id = child.client_order_id;
        request.idempotency_key = idempotency_key;
        request.account_id = child.acct_id;
        request.asset_class = child.biz == static_cast<uint8_t>(wire::Biz::kFuture)
                                  ? lumin::trade_gateway::AssetClass::kFutures
                                  : lumin::trade_gateway::AssetClass::kStock;
        request.symbol.assign(child.symbol, strnlen(child.symbol, sizeof(child.symbol)));
        request.side = child.side == static_cast<uint8_t>(wire::Side::kSell)
                           ? lumin::trade_gateway::Side::kSell
                           : lumin::trade_gateway::Side::kBuy;
        request.price_e4 = child.price;
        request.quantity = child.qty;
        request.position_flag = child.position_flag;

        bool reservation_consumed = false;
        const uint8_t reservation_kind = child.side == static_cast<uint8_t>(wire::Side::kSell) ? 2 : 1;
        const int64_t reservation_amount = child.price > 0 && child.qty <= std::numeric_limits<int64_t>::max() / child.price
                                               ? child.price * child.qty
                                               : std::numeric_limits<int64_t>::max();
        if (reservations_ != nullptr && child.parent_id != 0) {
            wire::ResvEvent reservation{};
            const bool reserved = reservations_->consume(child.parent_id, reservation_kind, child.qty,
                                                          reservation_amount, reservation);
            reservation_consumed = reserved;
            const int reservation_result = app_.publish_reservation_event(reservation);
            if (reservation_result != 0) {
                if (reserved) (void)release_consumed_reservation(child.parent_id, reservation_kind, child.qty,
                                                                  reservation_amount);
                return reservation_result;
            }
            if (!reserved) {
                wire::ExecutionReport rejected = base_report(child, 0);
                rejected.rpt_type = static_cast<uint8_t>(wire::RptType::kRiskRejected);
                rejected.reject_source = 1;
                rejected.err_code = reservation.err_code;
                rejected.report_seq = allocate_report_seq();
                if (rejected.report_seq == 0) return comm::kErrChannelUnavailable;
                rejected.ts_ns = static_cast<int64_t>(lumin::codec::epoch_ns_now());
                return app_.enqueue_external_report(rejected);
            }
        }

        const std::size_t report_cursor = core_.reports().size();
        const uint64_t gateway_id = core_.place(request);
        if (gateway_id == 0) {
            if (reservation_consumed) {
                const int result = release_consumed_reservation(child.parent_id, reservation_kind, child.qty,
                                                                 reservation_amount);
                if (result != 0) return result;
            }
            return comm::kErrChannelUnavailable;
        }
        bindings_[gateway_id] = Binding{child.parent_id, child.client_order_id, child.prod_id,
                                        static_cast<uint8_t>(child.biz), static_cast<uint8_t>(child.side)};
        child_to_gateway_[child.client_order_id] = gateway_id;

        const auto* order = core_.find(gateway_id);
        if (order == nullptr) {
            if (reservation_consumed) {
                const int result = release_consumed_reservation(child.parent_id, reservation_kind, child.qty,
                                                                 reservation_amount);
                if (result != 0) return result;
            }
            return comm::kErrChannelUnavailable;
        }
        if (order->status == lumin::trade_gateway::OrderStatus::kRejected) {
            if (reservation_consumed) {
                const int result = release_consumed_reservation(child.parent_id, reservation_kind, child.qty,
                                                                 reservation_amount);
                if (result != 0) return result;
            }
            if (core_.reports().size() != report_cursor) return drain_reports(report_cursor);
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
        if (reservations_ != nullptr && child.parent_id != 0) {
            const auto* order = core_.find(it->second);
            if (order != nullptr && order->leaves_qty > 0 &&
                (order->status == lumin::trade_gateway::OrderStatus::kCancelled ||
                 order->status == lumin::trade_gateway::OrderStatus::kPartFilledCancel)) {
                const uint8_t kind = child_to_kind(child);
                const int64_t amount = order->request.price_e4 > 0 &&
                                               order->leaves_qty <= std::numeric_limits<int64_t>::max() / order->request.price_e4
                                           ? order->request.price_e4 * order->leaves_qty
                                           : std::numeric_limits<int64_t>::max();
                if (release_consumed_reservation(child.parent_id, kind, order->leaves_qty, amount) != 0)
                    return comm::kErrChannelUnavailable;
            }
        }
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

    int release_consumed_reservation(uint64_t parent_id, uint8_t kind, int64_t qty, int64_t amount)
    {
        if (reservations_ == nullptr || parent_id == 0) return 0;
        wire::ResvEvent release{};
        if (!reservations_->release_consumed(parent_id, kind, qty, amount, release))
            return comm::kErrChannelUnavailable;
        return app_.publish_reservation_event(release);
    }

    TradeGwApp& app_;
    lumin::trade_gateway::GatewayCore& core_;
    ReservationLedger* reservations_ = nullptr;
    std::unordered_map<uint64_t, Binding> bindings_;
    std::unordered_map<uint64_t, uint64_t> child_to_gateway_;
    std::unordered_set<uint64_t> published_;

    uint8_t child_to_kind(const wire::ChildCancelMsg& child) const
    {
        const auto binding = bindings_.find(child_to_gateway_.at(child.client_order_id));
        return binding != bindings_.end() && binding->second.side == static_cast<uint8_t>(wire::Side::kSell) ? 2 : 1;
    }
};

}  // namespace lumin::gw
