#include "trade_gateway/core/core.hpp"

#include <limits>
#include <utility>

namespace lumin::trade_gateway {
namespace {

bool can_cancel(OrderStatus status)
{
    return status == OrderStatus::kReported || status == OrderStatus::kPartFilled;
}

bool can_apply_report(OrderStatus status, ReportType type)
{
    switch (type) {
        case ReportType::kAck:
            return status == OrderStatus::kUnreported;
        case ReportType::kFill:
            return status == OrderStatus::kReported || status == OrderStatus::kPartFilled;
        case ReportType::kCancelled:
        case ReportType::kCancelRejected:
            return status == OrderStatus::kReported || status == OrderStatus::kPartFilled;
        case ReportType::kReject:
            return status == OrderStatus::kUnreported || status == OrderStatus::kReported ||
                   status == OrderStatus::kPartFilled;
    }
    return false;
}

}  // namespace

GatewayCore::GatewayCore(std::shared_ptr<ITradingAdapter> adapter, std::shared_ptr<IStateStore> state,
                         std::shared_ptr<IRiskChecker> risk)
    : adapter_(std::move(adapter)), state_(std::move(state)), risk_(std::move(risk))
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
    adapter_->set_report_sink([this](const ExecutionReport& report) { on_report(report); });
}

void GatewayCore::start()
{
    if (persistence_healthy_) adapter_->start();
}

void GatewayCore::stop()
{
    adapter_->stop();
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

    const SendResult sent = adapter_->place(request, id);
    if (sent == SendResult::kRejected) {
        // 适配器可能拒绝但没有产生回报，仍然把废单状态作为 Redis 提交。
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

bool GatewayCore::cancel(uint64_t id)
{
    if (!persistence_healthy_) return false;
    auto i = orders_.find(id);
    if (i == orders_.end() || !can_cancel(i->second.status)) return false;

    auto next = snapshot();
    next.last_event = StateEvent::kCancelRequested;
    if (!commit(next)) return false;
    // 撤单请求本身不改变业务状态，Redis 提交后再调用柜台。
    const SendResult sent = adapter_->cancel(id);
    return sent == SendResult::kAccepted;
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
    if (!persistence_healthy_ || gateway_seq_ == std::numeric_limits<uint64_t>::max()) return 0;
    auto next = snapshot();
    next.gateway_seq = gateway_seq_ + 1;
    if (!commit(next)) return 0;
    gateway_seq_ = next.gateway_seq;
    return gateway_seq_;
}

void GatewayCore::on_report(const ExecutionReport& report)
{
    if (!persistence_healthy_ || report.report_seq == 0 || !processed_reports_.insert(report.report_seq).second) return;

    auto next = snapshot();
    next.processed_reports.insert(report.report_seq);
    auto i = next.orders.find(report.cl_ord_id);
    if (i == next.orders.end()) {
        next.last_event = StateEvent::kNone;
        if (!commit(next)) processed_reports_.erase(report.report_seq);
        return;
    }
    if (!can_apply_report(i->second.status, report.type)) {
        // 乱序或终态回报安全丢弃；去重标记也要持久化，重启后不能再次应用。
        next.last_event = StateEvent::kNone;
        if (!commit(next)) processed_reports_.erase(report.report_seq);
        return;
    }

    auto& order = i->second;
    switch (report.type) {
        case ReportType::kAck:
            order.status = OrderStatus::kReported;
            next.last_event = StateEvent::kOrderAcked;
            break;
        case ReportType::kFill: {
            if (report.quantity <= 0 || report.quantity > order.leaves_qty) {
                processed_reports_.erase(report.report_seq);
                return;
            }
            const auto old = order.cum_qty;
            order.cum_qty += report.quantity;
            order.leaves_qty -= report.quantity;
            order.avg_price_e4 = ((order.avg_price_e4 * old) + report.price_e4 * report.quantity) / order.cum_qty;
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
    order.last_report_seq = report.report_seq;
    next.gateway_seq = gateway_seq_ + 1;
    if (!commit(next)) {
        processed_reports_.erase(report.report_seq);
        return;
    }

    orders_[report.cl_ord_id] = order;
    gateway_seq_ = next.gateway_seq;
    reports_.push_back(report);
    reports_.back().report_seq = gateway_seq_;
}

}  // namespace lumin::trade_gateway
