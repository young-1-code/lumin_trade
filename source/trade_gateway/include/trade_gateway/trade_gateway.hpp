#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace lumin::trade_gateway {

enum class Side { Buy, Sell };
enum class ReportType { Ack, Fill, Cancelled, CancelRejected, Reject };
enum class OrderStatus {
  Unreported,       // 未报
  Reported,         // 已报
  Filled,           // 成交
  PartFilled,       // 部成
  PartFilledCancel, // 部成部撤
  Cancelled,        // 全撤
  Rejected,         // 废单
  CancelRejected    // 撤废
};

struct OrderRequest {
  uint64_t request_id{};
  std::string idempotency_key;
  uint64_t account_id{};
  std::string symbol;
  Side side{Side::Buy};
  int64_t price_e4{};
  int64_t quantity{};
};

struct ExecutionReport {
  ReportType type{};
  uint64_t cl_ord_id{};
  uint64_t report_seq{};
  int64_t price_e4{};
  int64_t quantity{};
  uint32_t error_code{};
  std::string error_text;
};

struct Order {
  uint64_t cl_ord_id{};
  OrderRequest request;
  OrderStatus status{OrderStatus::Unreported};
  int64_t leaves_qty{};
  int64_t cum_qty{};
  int64_t avg_price_e4{};
  uint64_t last_report_seq{};
};

enum class AdapterState { Disconnected, Connected };
enum class SendResult { Accepted, Unavailable, Rejected };
enum class RiskCode { Pass = 0, InvalidRequest = 100, KillSwitch = 101 };

struct RiskDecision {
  RiskCode code{RiskCode::Pass};
  std::string message;
  bool passed() const { return code == RiskCode::Pass; }
};

class IRiskChecker {
public:
  virtual ~IRiskChecker() = default;
  virtual RiskDecision check(const OrderRequest&) const = 0;
};

class BasicRiskChecker final : public IRiskChecker {
public:
  RiskDecision check(const OrderRequest& request) const override;
  void set_kill_switch(bool enabled) { kill_switch_ = enabled; }
  bool kill_switch() const { return kill_switch_; }
private:
  bool kill_switch_{false};
};

using ReportSink = std::function<void(const ExecutionReport&)>;

class ITradingAdapter {
public:
  virtual ~ITradingAdapter() = default;
  virtual void start() = 0;
  virtual void stop() = 0;
  virtual AdapterState state() const = 0;
  virtual SendResult place(const OrderRequest&, uint64_t cl_ord_id) = 0;
  virtual SendResult cancel(uint64_t cl_ord_id) = 0;
  virtual void set_report_sink(ReportSink sink) = 0;
};

class MockAdapter final : public ITradingAdapter {
public:
  enum class PlaceMode { Ack, Reject, Fill, PartialFill };

  void start() override;
  void stop() override;
  AdapterState state() const override { return state_; }
  SendResult place(const OrderRequest&, uint64_t cl_ord_id) override;
  SendResult cancel(uint64_t cl_ord_id) override;
  void set_report_sink(ReportSink sink) override { sink_ = std::move(sink); }

  void set_place_mode(PlaceMode mode) { place_mode_ = mode; }
  void set_cancel_rejected(bool value) { cancel_rejected_ = value; }
  void emit_duplicate_last_report();

private:
  void emit(ExecutionReport report);
  AdapterState state_{AdapterState::Disconnected};
  PlaceMode place_mode_{PlaceMode::Ack};
  bool cancel_rejected_{false};
  uint64_t report_seq_{0};
  ExecutionReport last_report_{};
  ReportSink sink_;
};

class Journal {
public:
  enum class Event { Accepted, Report, CancelRequested };
  struct Record { Event event; uint64_t cl_ord_id; OrderStatus status; };
  virtual ~Journal() = default;
  virtual void append(Event event, uint64_t cl_ord_id, OrderStatus status);
  const std::vector<Record>& records() const { return records_; }
protected:
  std::vector<Record> records_;
};

class FileJournal final : public Journal {
public:
  explicit FileJournal(std::string path);
  void append(Event event, uint64_t cl_ord_id, OrderStatus status) override;
  bool healthy() const { return healthy_; }
private:
  void load();
  std::string path_;
  bool healthy_{true};
};

class GatewayCore {
public:
  explicit GatewayCore(std::shared_ptr<ITradingAdapter> adapter,
                       std::shared_ptr<Journal> journal = std::make_shared<Journal>(),
                       std::shared_ptr<IRiskChecker> risk = std::make_shared<BasicRiskChecker>());

  void start();
  void stop();
  uint64_t place(const OrderRequest& request);
  bool cancel(uint64_t cl_ord_id);
  const Order* find(uint64_t cl_ord_id) const;
  uint64_t idempotent_result(uint64_t account_id, const std::string& key) const;
  const std::vector<ExecutionReport>& reports() const { return reports_; }
  const Journal& journal() const { return *journal_; }

private:
  void on_report(const ExecutionReport& report);
  bool valid(const OrderRequest& request) const;
  std::shared_ptr<ITradingAdapter> adapter_;
  std::shared_ptr<Journal> journal_;
  std::shared_ptr<IRiskChecker> risk_;
  uint64_t next_cl_ord_id_{1};
  uint64_t gateway_seq_{0};
  std::unordered_map<uint64_t, Order> orders_;
  std::unordered_map<std::string, uint64_t> idempotency_;
  std::unordered_set<uint64_t> processed_reports_;
  std::vector<ExecutionReport> reports_;
};

} // namespace lumin::trade_gateway
