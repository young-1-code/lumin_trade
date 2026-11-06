#pragma once
#include "trade_gateway/domain/domain.hpp"
#include <functional>
#include <utility>
namespace lumin::trade_gateway {
using ReportSink = std::function<void(const ExecutionReport&)>;
class ITradingAdapter { public: virtual ~ITradingAdapter() = default; virtual void start() = 0; virtual void stop() = 0; virtual AdapterState state() const = 0; virtual SendResult place(const OrderRequest&, uint64_t) = 0; virtual SendResult cancel(uint64_t) = 0; virtual void set_report_sink(ReportSink) = 0; };
class MockAdapter final : public ITradingAdapter {
public:
  enum class PlaceMode { Ack, Reject, Fill, PartialFill };
  void start() override; void stop() override; AdapterState state() const override { return state_; }
  SendResult place(const OrderRequest&, uint64_t) override; SendResult cancel(uint64_t) override; void set_report_sink(ReportSink sink) override { sink_ = std::move(sink); }
  void set_place_mode(PlaceMode mode) { place_mode_ = mode; } void set_cancel_rejected(bool value) { cancel_rejected_ = value; } void emit_duplicate_last_report();
private: void emit(ExecutionReport); AdapterState state_{AdapterState::Disconnected}; PlaceMode place_mode_{PlaceMode::Ack}; bool cancel_rejected_{false}; uint64_t report_seq_{0}; ExecutionReport last_report_{}; ReportSink sink_;
};
} // namespace lumin::trade_gateway
