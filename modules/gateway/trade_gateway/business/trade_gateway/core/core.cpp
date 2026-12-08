#include "trade_gateway/core/core.hpp"

#include <limits>
#include <utility>

namespace lumin::trade_gateway {
namespace {

bool can_cancel(OrderStatus status)
{
    return status == OrderStatus::kReported || status == OrderStatus::kPartFilled ||
           status == OrderStatus::kCancelRejected;
}

bool can_apply_report(OrderStatus status, ReportType type)
{
    switch (type) {
        case ReportType::kAck:
            return status == OrderStatus::kUnreported;
        case ReportType::kFill:
            return can_cancel(status);
        case ReportType::kCancelled:
        case ReportType::kCancelRejected:
            return can_cancel(status);
        case ReportType::kReject:
            return status == OrderStatus::kUnreported || can_cancel(status);
    }
    return false;
}

}  // namespace

GatewayCore::GatewayCore(std::shared_ptr<AccountAdapterManager> account_manager,
                         std::shared_ptr<IStateStore> state, std::shared_ptr<IRiskChecker> risk)
    : account_manager_(std::move(account_manager)), state_(std::move(state)), risk_(std::move(risk))
{
    StateSnapshot restored;
    if (!state_ || !state_->load(restored) || restored.version != StateSnapshot::kVersion ||
        restored.next_cl_ord_id == 0) {
        persistence_healthy_ = false;
    } else {
        next_cl_ord_id_ = restored.next_cl_ord_id;
        gateway_seq_ = restored.gateway_seq;
        state_revision_ = restored.revision;
        last_state_event_ = restored.last_event;
        orders_ = std::move(restored.orders);
        idempotency_ = std::move(restored.idempotency);
        processed_reports_ = std::move(restored.processed_reports);
    }
    if (account_manager_) {
        account_manager_->set_stock_order_sink([this](const StockOrderPush& push) {
            ExecutionReport report;
            report.type = push.order.status == 3
                              ? ReportType::kCancelled
                              : (push.order.status == 4 ? ReportType::kReject
                                                         : (push.order.status == 5 ? ReportType::kCancelRejected
                                                                                    : ReportType::kAck));
            report.cl_ord_id = push.internal_order_id;
            report.report_seq = 0;
            report.price_e4 = push.order.price_e4;
            report.quantity = push.order.quantity;
            report.error_code = push.vendor_error_code;
            report.error_text = push.message;
            on_report(report);
        });
        account_manager_->set_stock_trade_sink([this](const StockTradePush& push) {
            ExecutionReport report;
            report.type = ReportType::kFill;
            report.cl_ord_id = push.internal_order_id;
            report.report_seq = 0;
            report.price_e4 = push.price_e4;
            report.quantity = push.quantity;
            on_report(report);
        });
        account_manager_->set_futures_order_sink([this](const FuturesOrderPush& push) {
            ExecutionReport report;
            report.type = push.order.status == 3
                              ? ReportType::kCancelled
                              : (push.order.status == 4 ? ReportType::kReject
                                                         : (push.order.status == 5 ? ReportType::kCancelRejected
                                                                                    : ReportType::kAck));
            report.cl_ord_id = push.internal_order_id;
            report.report_seq = 0;
            report.price_e4 = push.order.price_e4;
            report.quantity = push.order.quantity;
            report.error_code = push.vendor_error_code;
            report.error_text = push.message;
            on_report(report);
        });
        account_manager_->set_futures_trade_sink([this](const FuturesTradePush& push) {
            ExecutionReport report;
            report.type = ReportType::kFill;
            report.cl_ord_id = push.internal_order_id;
            report.report_seq = 0;
            report.price_e4 = push.price_e4;
            report.quantity = push.quantity;
            on_report(report);
        });
    }
}

void GatewayCore::start()
{
    // Account sessions are activated explicitly through AccountAdapterManager::login.
}

void GatewayCore::stop()
{
    if (account_manager_) {
        (void)account_manager_->logout_all();
        (void)account_manager_->shutdown_unused_runtimes();
    }
}

bool GatewayCore::valid(const OrderRequest& request) const
{
    return risk_->check(request).passed();
}

StateSnapshot GatewayCore::snapshot() const
{
    StateSnapshot result;
    result.revision = state_revision_;
    result.next_cl_ord_id = next_cl_ord_id_;
    result.gateway_seq = gateway_seq_;
    result.last_event = last_state_event_;
    result.orders = orders_;
    result.idempotency = idempotency_;
    result.processed_reports = processed_reports_;
    return result;
}

bool GatewayCore::commit(StateSnapshot next)
{
    if (!persistence_healthy_ || !state_ || next.version != StateSnapshot::kVersion) return false;
    next.revision = state_revision_ + 1;
    if (!state_->commit(next)) {
        persistence_healthy_ = false;
        return false;
    }
    state_revision_ = next.revision;
    last_state_event_ = next.last_event;
    return true;
}

uint64_t GatewayCore::place(const OrderRequest& request)
{
    if (!persistence_healthy_) return 0;
    const auto key = std::to_string(request.account_id) + ":" + request.idempotency_key;
    if (const auto i = idempotency_.find(key); i != idempotency_.end()) return i->second;

    const auto id = next_cl_ord_id_;
    Order order{id, request, valid(request) ? OrderStatus::kUnreported : OrderStatus::kRejected, request.quantity, 0, 0, 0};

    auto next = snapshot();
    next.next_cl_ord_id = id + 1;
    next.idempotency[key] = id;
    next.orders[id] = order;
    next.last_event = order.status == OrderStatus::kRejected ? StateEvent::kOrderRejected : StateEvent::kOrderAccepted;
    if (!commit(next)) return 0;

    next_cl_ord_id_ = next.next_cl_ord_id;
    idempotency_[key] = id;
    orders_[id] = order;
    if (order.status == OrderStatus::kRejected) return id;

    if (account_manager_) {
        AdapterResult sent;
        if (request.asset_class == AssetClass::kStock) {
            StockOrderRequest stock;
            stock.account = FundAccountKey{AssetClass::kStock, request.account_id};
            stock.internal_order_id = id;
            stock.symbol = request.symbol;
            stock.side = request.side;
            stock.price_e4 = request.price_e4;
            stock.quantity = request.quantity;
            stock.idempotency_key = request.idempotency_key;
            sent = account_manager_->place_order(stock);
        } else {
            FuturesOrderRequest futures;
            futures.account = FundAccountKey{AssetClass::kFutures, request.account_id};
            futures.internal_order_id = id;
            futures.contract = request.symbol;
            futures.side = request.side;
            futures.offset = request.position_flag == 3
                                 ? FuturesOffset::kCloseToday
                                 : request.position_flag == 2 ? FuturesOffset::kClose : FuturesOffset::kOpen;
            futures.price_e4 = request.price_e4;
            futures.quantity = request.quantity;
            futures.idempotency_key = request.idempotency_key;
            sent = account_manager_->place_order(futures);
        }
        if (!sent.ok()) {
            auto rejected = snapshot();
            auto i = rejected.orders.find(id);
            if (i != rejected.orders.end() && i->second.status == OrderStatus::kUnreported) {
                i->second.status = OrderStatus::kRejected;
                rejected.last_event = StateEvent::kOrderRejected;
                if (commit(rejected)) orders_[id].status = OrderStatus::kRejected;
            }
        }
        return id;
    }

    return id;
}

bool GatewayCore::cancel(uint64_t id)
{
    if (!persistence_healthy_) return false;
    auto i = orders_.find(id);
    if (i == orders_.end() || !can_cancel(i->second.status)) return false;

    auto next = snapshot();
    next.last_event = StateEvent::kCancelRequested;
    if (!commit(next)) return false;
    // 撤单请求本身不改变业务状态，Redis 提交后再调用柜台。
    if (account_manager_) {
        const auto& request = i->second.request;
        AdapterResult sent;
        if (request.asset_class == AssetClass::kStock) {
            sent = account_manager_->cancel_order(
                StockCancelRequest{FundAccountKey{AssetClass::kStock, request.account_id}, id, {}, {}});
        } else {
            sent = account_manager_->cancel_order(
                FuturesCancelRequest{FundAccountKey{AssetClass::kFutures, request.account_id}, id, {}, {}});
        }
        return sent.ok();
    }
    return false;
}

const Order* GatewayCore::find(uint64_t id) const
{
    const auto i = orders_.find(id);
    return i == orders_.end() ? nullptr : &i->second;
}

uint64_t GatewayCore::idempotent_result(uint64_t account, const std::string& key) const
{
    const auto i = idempotency_.find(std::to_string(account) + ":" + key);
    return i == idempotency_.end() ? 0 : i->second;
}

uint64_t GatewayCore::allocate_report_seq()
{
    std::lock_guard<std::mutex> lock(report_mutex_);
    if (!persistence_healthy_ || gateway_seq_ == std::numeric_limits<uint64_t>::max()) return 0;
    auto next = snapshot();
    next.gateway_seq = gateway_seq_ + 1;
    if (!commit(next)) return 0;
    gateway_seq_ = next.gateway_seq;
    return gateway_seq_;
}

void GatewayCore::on_report(const ExecutionReport& report)
{
    std::lock_guard<std::mutex> lock(report_mutex_);
    if (!persistence_healthy_) return;
    // Adapter report_seq values are local to an SDK session. Only the gateway
    // sequence is durable and globally ordered across all accounts/vendors.
    ExecutionReport normalized = report;
    if (gateway_seq_ == std::numeric_limits<uint64_t>::max()) return;
    normalized.report_seq = gateway_seq_ + 1;
    if (!processed_reports_.insert(normalized.report_seq).second) return;

    auto next = snapshot();
    // Every callback consumes one gateway sequence, including a stale,
    // unknown, or malformed report that is safely discarded below. Persisting
    // the sequence prevents the next callback from reusing it after restart.
    next.gateway_seq = normalized.report_seq;
    next.processed_reports.insert(normalized.report_seq);
    auto i = next.orders.find(normalized.cl_ord_id);
    if (i == next.orders.end()) {
        next.last_event = StateEvent::kNone;
        if (!commit(next)) {
            processed_reports_.erase(normalized.report_seq);
        } else {
            gateway_seq_ = next.gateway_seq;
        }
        return;
    }
    if (!can_apply_report(i->second.status, normalized.type)) {
        // 乱序或终态回报安全丢弃；去重标记也要持久化，重启后不能再次应用。
        next.last_event = StateEvent::kNone;
        if (!commit(next)) {
            processed_reports_.erase(normalized.report_seq);
        } else {
            gateway_seq_ = next.gateway_seq;
        }
        return;
    }

    auto& order = i->second;
    switch (normalized.type) {
        case ReportType::kAck:
            order.status = OrderStatus::kReported;
            next.last_event = StateEvent::kOrderAcked;
            break;
        case ReportType::kFill: {
            if (normalized.quantity <= 0 || normalized.quantity > order.leaves_qty) {
                next.last_event = StateEvent::kNone;
                if (!commit(next)) {
                    processed_reports_.erase(normalized.report_seq);
                } else {
                    gateway_seq_ = next.gateway_seq;
                }
                return;
            }
            const auto old = order.cum_qty;
            order.cum_qty += normalized.quantity;
            order.leaves_qty -= normalized.quantity;
            order.avg_price_e4 = ((order.avg_price_e4 * old) + normalized.price_e4 * normalized.quantity) / order.cum_qty;
            order.status = order.leaves_qty == 0 ? OrderStatus::kFilled : OrderStatus::kPartFilled;
            next.last_event = StateEvent::kFillReceived;
            break;
        }
        case ReportType::kCancelled:
            order.status = order.cum_qty == 0 ? OrderStatus::kCancelled : OrderStatus::kPartFilledCancel;
            next.last_event = StateEvent::kCancelled;
            break;
        case ReportType::kCancelRejected:
            order.status = OrderStatus::kCancelRejected;
            next.last_event = StateEvent::kCancelRejected;
            break;
        case ReportType::kReject:
            order.status = OrderStatus::kRejected;
            next.last_event = StateEvent::kOrderRejected;
            break;
    }
    order.last_report_seq = normalized.report_seq;
    if (!commit(next)) {
        processed_reports_.erase(normalized.report_seq);
        return;
    }

    orders_[normalized.cl_ord_id] = order;
    gateway_seq_ = next.gateway_seq;
    reports_.push_back(normalized);
    reports_.back().report_seq = gateway_seq_;
}

}  // namespace lumin::trade_gateway
