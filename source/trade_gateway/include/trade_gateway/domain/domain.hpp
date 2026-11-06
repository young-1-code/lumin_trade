#pragma once
#include <cstdint>
#include <string>
namespace lumin::trade_gateway {
enum class Side { Buy, Sell };
enum class ReportType { Ack, Fill, Cancelled, CancelRejected, Reject };
enum class OrderStatus { Unreported, Reported, Filled, PartFilled, PartFilledCancel, Cancelled, Rejected, CancelRejected };
enum class AdapterState { Disconnected, Connected };
enum class SendResult { Accepted, Unavailable, Rejected };
struct OrderRequest { uint64_t request_id{}; std::string idempotency_key; uint64_t account_id{}; std::string symbol; Side side{Side::Buy}; int64_t price_e4{}; int64_t quantity{}; };
struct ExecutionReport { ReportType type{}; uint64_t cl_ord_id{}; uint64_t report_seq{}; int64_t price_e4{}; int64_t quantity{}; uint32_t error_code{}; std::string error_text; };
struct Order { uint64_t cl_ord_id{}; OrderRequest request; OrderStatus status{OrderStatus::Unreported}; int64_t leaves_qty{}; int64_t cum_qty{}; int64_t avg_price_e4{}; uint64_t last_report_seq{}; };
} // namespace lumin::trade_gateway
