#include "trade_gateway/adapter/adapter.hpp"
#include <algorithm>
namespace lumin::trade_gateway {
void MockAdapter::start() { state_ = AdapterState::Connected; }
void MockAdapter::stop() { state_ = AdapterState::Disconnected; }
void MockAdapter::emit(ExecutionReport report) { report.report_seq = ++report_seq_; last_report_ = report; if (sink_) sink_(report); }
SendResult MockAdapter::place(const OrderRequest& request, uint64_t id) {
  if (state_ != AdapterState::Connected) return SendResult::Unavailable;
  if (place_mode_ == PlaceMode::Reject) emit({ReportType::Reject, id, 0, request.price_e4, 0, 1001, "mock reject"});
  else { emit({ReportType::Ack, id, 0, request.price_e4, request.quantity, 0, {}}); if (place_mode_ == PlaceMode::Fill) emit({ReportType::Fill, id, 0, request.price_e4, request.quantity, 0, {}}); else if (place_mode_ == PlaceMode::PartialFill) emit({ReportType::Fill, id, 0, request.price_e4, std::max<int64_t>(1, request.quantity / 2), 0, {}}); }
  return SendResult::Accepted;
}
SendResult MockAdapter::cancel(uint64_t id) { if (state_ != AdapterState::Connected) return SendResult::Unavailable; if (cancel_rejected_) emit({ReportType::CancelRejected, id, 0, 0, 0, 2001, "mock cancel reject"}); else emit({ReportType::Cancelled, id, 0, 0, 0, 0, {}}); return SendResult::Accepted; }
void MockAdapter::emit_duplicate_last_report() { if (sink_ && last_report_.cl_ord_id != 0) sink_(last_report_); }
} // namespace lumin::trade_gateway
