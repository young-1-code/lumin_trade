#include "trade_gateway/core/core.hpp"
namespace lumin::trade_gateway {
GatewayCore::GatewayCore(std::shared_ptr<ITradingAdapter> adapter, std::shared_ptr<Journal> journal,
                         std::shared_ptr<IRiskChecker> risk)
    : adapter_(std::move(adapter)), journal_(std::move(journal)), risk_(std::move(risk))
{
    adapter_->set_report_sink([this](const ExecutionReport& r) { on_report(r); });
}
void GatewayCore::start()
{
    adapter_->start();
}
void GatewayCore::stop()
{
    adapter_->stop();
}
bool GatewayCore::valid(const OrderRequest& request) const
{
    return risk_->check(request).passed();
}
uint64_t GatewayCore::place(const OrderRequest& request)
{
    const auto key = std::to_string(request.account_id) + ":" + request.idempotency_key;
    if (const auto i = idempotency_.find(key); i != idempotency_.end()) return i->second;
    const auto id = next_cl_ord_id_++;
    idempotency_[key] = id;
    Order order{id, request, OrderStatus::kUnreported, request.quantity, 0, 0, 0};
    orders_.emplace(id, order);
    if (!valid(request)) {
        order.status = OrderStatus::kRejected;
        orders_[id] = order;
        journal_->append(Journal::Event::kAccepted, id, order.status);
        return id;
    }
    journal_->append(Journal::Event::kAccepted, id, order.status);
    if (adapter_->place(request, id) == SendResult::kRejected) orders_[id].status = OrderStatus::kRejected;
    return id;
}
bool GatewayCore::cancel(uint64_t id)
{
    auto i = orders_.find(id);
    if (i == orders_.end() ||
        (i->second.status != OrderStatus::kReported && i->second.status != OrderStatus::kPartFilled))
        return false;
    journal_->append(Journal::Event::kCancelRequested, id, i->second.status);
    return adapter_->cancel(id) == SendResult::kAccepted;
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
void GatewayCore::on_report(const ExecutionReport& report)
{
    if (!processed_reports_.insert(report.report_seq).second) return;
    auto i = orders_.find(report.cl_ord_id);
    if (i == orders_.end()) return;
    auto& o = i->second;
    switch (report.type) {
        case ReportType::kAck:
            if (o.status == OrderStatus::kUnreported) o.status = OrderStatus::kReported;
            break;
        case ReportType::kFill: {
            if (report.quantity <= 0 || report.quantity > o.leaves_qty) return;
            const auto old = o.cum_qty;
            o.cum_qty += report.quantity;
            o.leaves_qty -= report.quantity;
            o.avg_price_e4 = ((o.avg_price_e4 * old) + report.price_e4 * report.quantity) / o.cum_qty;
            o.status = o.leaves_qty == 0 ? OrderStatus::kFilled : OrderStatus::kPartFilled;
            break;
        }
        case ReportType::kCancelled:
            o.status = o.cum_qty == 0 ? OrderStatus::kCancelled : OrderStatus::kPartFilledCancel;
            break;
        case ReportType::kCancelRejected:
            o.status = OrderStatus::kCancelRejected;
            break;
        case ReportType::kReject:
            o.status = OrderStatus::kRejected;
            break;
    }
    journal_->append(Journal::Event::kReport, report.cl_ord_id, o.status);
    auto published = report;
    published.report_seq = ++gateway_seq_;
    reports_.push_back(std::move(published));
}
}  // namespace lumin::trade_gateway
