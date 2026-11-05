#include "trade_gateway/trade_gateway.hpp"

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace lumin::trade_gateway {

void MockAdapter::start() { state_ = AdapterState::Connected; }
void MockAdapter::stop() { state_ = AdapterState::Disconnected; }

void MockAdapter::emit(ExecutionReport report) {
  report.report_seq = ++report_seq_;
  last_report_ = report;
  if (sink_) sink_(report);
}

SendResult MockAdapter::place(const OrderRequest& request, uint64_t cl_ord_id) {
  if (state_ != AdapterState::Connected) return SendResult::Unavailable;
  if (place_mode_ == PlaceMode::Reject) {
    emit({ReportType::Reject, cl_ord_id, 0, request.price_e4, 0, 1001, "mock reject"});
  } else {
    emit({ReportType::Ack, cl_ord_id, 0, request.price_e4, request.quantity, 0, {}});
    if (place_mode_ == PlaceMode::Fill) {
      emit({ReportType::Fill, cl_ord_id, 0, request.price_e4, request.quantity, 0, {}});
    } else if (place_mode_ == PlaceMode::PartialFill) {
      const auto part = std::max<int64_t>(1, request.quantity / 2);
      emit({ReportType::Fill, cl_ord_id, 0, request.price_e4, part, 0, {}});
    }
  }
  return SendResult::Accepted;
}

SendResult MockAdapter::cancel(uint64_t cl_ord_id) {
  if (state_ != AdapterState::Connected) return SendResult::Unavailable;
  if (cancel_rejected_) {
    emit({ReportType::CancelRejected, cl_ord_id, 0, 0, 0, 2001, "mock cancel reject"});
  } else {
    emit({ReportType::Cancelled, cl_ord_id, 0, 0, 0, 0, {}});
  }
  return SendResult::Accepted;
}

void MockAdapter::emit_duplicate_last_report() {
  if (sink_ && last_report_.cl_ord_id != 0) sink_(last_report_);
}

RiskDecision BasicRiskChecker::check(const OrderRequest& request) const {
  if (kill_switch_) return {RiskCode::KillSwitch, "gateway kill switch"};
  if (request.account_id == 0 || request.symbol.empty() ||
      request.idempotency_key.empty() || request.price_e4 <= 0 || request.quantity <= 0) {
    return {RiskCode::InvalidRequest, "invalid order request"};
  }
  return {};
}

void Journal::append(Event event, uint64_t cl_ord_id, OrderStatus status) {
  records_.push_back({event, cl_ord_id, status});
}

namespace {
constexpr uint32_t kJournalMagic = 0x4c544a31; // LTJ1
struct DiskRecord {
  uint32_t magic;
  uint8_t event;
  uint8_t status;
  uint16_t reserved;
  uint64_t cl_ord_id;
};

uint8_t status_value(OrderStatus status) {
  return static_cast<uint8_t>(status);
}
}

FileJournal::FileJournal(std::string path) : path_(std::move(path)) { load(); }

void FileJournal::load() {
  std::ifstream input(path_, std::ios::binary);
  if (!input) return;
  DiskRecord disk{};
  while (input.read(reinterpret_cast<char*>(&disk), sizeof(disk))) {
    if (disk.magic != kJournalMagic || disk.event > 2 || disk.status > 7) {
      healthy_ = false;
      break;
    }
    records_.push_back({static_cast<Event>(disk.event), disk.cl_ord_id,
                        static_cast<OrderStatus>(disk.status)});
  }
  if (!input.eof()) healthy_ = false;
}

void FileJournal::append(Event event, uint64_t cl_ord_id, OrderStatus status) {
  if (!healthy_) return;
  DiskRecord disk{kJournalMagic, static_cast<uint8_t>(event), status_value(status), 0, cl_ord_id};
  std::ofstream output(path_, std::ios::binary | std::ios::app);
  if (!output || !output.write(reinterpret_cast<const char*>(&disk), sizeof(disk))) {
    healthy_ = false;
    return;
  }
  output.flush();
  Journal::append(event, cl_ord_id, status);
}

GatewayCore::GatewayCore(std::shared_ptr<ITradingAdapter> adapter,
                         std::shared_ptr<Journal> journal,
                         std::shared_ptr<IRiskChecker> risk)
    : adapter_(std::move(adapter)), journal_(std::move(journal)), risk_(std::move(risk)) {
  adapter_->set_report_sink([this](const ExecutionReport& report) { on_report(report); });
}

void GatewayCore::start() { adapter_->start(); }
void GatewayCore::stop() { adapter_->stop(); }

bool GatewayCore::valid(const OrderRequest& request) const { return risk_->check(request).passed(); }

uint64_t GatewayCore::place(const OrderRequest& request) {
  const auto key = std::to_string(request.account_id) + ":" + request.idempotency_key;
  if (const auto it = idempotency_.find(key); it != idempotency_.end()) return it->second;
  const auto cl_ord_id = next_cl_ord_id_++;
  idempotency_[key] = cl_ord_id;
  Order order{cl_ord_id, request, OrderStatus::Unreported, request.quantity, 0, 0, 0};
  orders_.emplace(cl_ord_id, order);
  if (!valid(request)) {
    order.status = OrderStatus::Rejected;
    orders_[cl_ord_id] = order;
    journal_->append(Journal::Event::Accepted, cl_ord_id, order.status);
    return cl_ord_id;
  }
  journal_->append(Journal::Event::Accepted, cl_ord_id, order.status);
  const auto result = adapter_->place(request, cl_ord_id);
  if (result == SendResult::Unavailable) {
    // The order remains 未报; it was accepted by the gateway but not submitted.
    return cl_ord_id;
  }
  if (result == SendResult::Rejected) {
    orders_[cl_ord_id].status = OrderStatus::Rejected;
  }
  return cl_ord_id;
}

bool GatewayCore::cancel(uint64_t cl_ord_id) {
  auto it = orders_.find(cl_ord_id);
  if (it == orders_.end() ||
      (it->second.status != OrderStatus::Reported && it->second.status != OrderStatus::PartFilled)) {
    return false;
  }
  journal_->append(Journal::Event::CancelRequested, cl_ord_id, it->second.status);
  return adapter_->cancel(cl_ord_id) == SendResult::Accepted;
}

const Order* GatewayCore::find(uint64_t cl_ord_id) const {
  const auto it = orders_.find(cl_ord_id);
  return it == orders_.end() ? nullptr : &it->second;
}

uint64_t GatewayCore::idempotent_result(uint64_t account_id, const std::string& key) const {
  const auto it = idempotency_.find(std::to_string(account_id) + ":" + key);
  return it == idempotency_.end() ? 0 : it->second;
}

void GatewayCore::on_report(const ExecutionReport& report) {
  if (!processed_reports_.insert(report.report_seq).second) return;
  auto it = orders_.find(report.cl_ord_id);
  if (it == orders_.end()) return;
  auto& order = it->second;
  switch (report.type) {
    case ReportType::Ack:
      if (order.status == OrderStatus::Unreported) order.status = OrderStatus::Reported;
      break;
    case ReportType::Fill: {
      if (report.quantity <= 0 || report.quantity > order.leaves_qty) return;
      const auto old_cum = order.cum_qty;
      order.cum_qty += report.quantity;
      order.leaves_qty -= report.quantity;
      order.avg_price_e4 = ((order.avg_price_e4 * old_cum) +
                            (report.price_e4 * report.quantity)) / order.cum_qty;
      order.status = order.leaves_qty == 0 ? OrderStatus::Filled : OrderStatus::PartFilled;
      break;
    }
    case ReportType::Cancelled:
      order.status = order.cum_qty == 0 ? OrderStatus::Cancelled : OrderStatus::PartFilledCancel;
      break;
    case ReportType::CancelRejected:
      order.status = OrderStatus::CancelRejected;
      break;
    case ReportType::Reject:
      order.status = OrderStatus::Rejected;
      break;
  }
  journal_->append(Journal::Event::Report, report.cl_ord_id, order.status);
  auto published = report;
  published.report_seq = ++gateway_seq_;
  reports_.push_back(std::move(published));
}

} // namespace lumin::trade_gateway
