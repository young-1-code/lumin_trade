#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <tuple>

namespace lumin::trade_gateway {
enum class AssetClass : uint8_t { kStock = 1, kFutures = 2 };
enum class Vendor : uint16_t {
    kMock = 0,
    kLdp = 1,
    kAtp = 2,
    kMacli = 3,
    kCtp = 101,
    kYida = 102,
};

// A fund account is scoped by asset class because stock and futures brokers
// may reuse the same numeric account identifier.
struct FundAccountKey {
    AssetClass asset_class{AssetClass::kStock};
    uint64_t fund_account_id{};

    friend bool operator==(const FundAccountKey& lhs, const FundAccountKey& rhs)
    {
        return lhs.asset_class == rhs.asset_class && lhs.fund_account_id == rhs.fund_account_id;
    }
    friend bool operator!=(const FundAccountKey& lhs, const FundAccountKey& rhs) { return !(lhs == rhs); }
};

struct FundAccountKeyHash {
    std::size_t operator()(const FundAccountKey& key) const noexcept
    {
        const auto asset = static_cast<std::size_t>(key.asset_class);
        return std::hash<uint64_t>{}(key.fund_account_id) ^ (asset << 1);
    }
};

inline std::string to_string(const FundAccountKey& key)
{
    return std::to_string(static_cast<unsigned>(key.asset_class)) + ":" +
           std::to_string(key.fund_account_id);
}

enum class Side { kBuy, kSell };
enum class ReportType { kAck, kFill, kCancelled, kCancelRejected, kReject };
enum class OrderStatus {
    kUnreported,
    kReported,
    kFilled,
    kPartFilled,
    kPartFilledCancel,
    kCancelled,
    kRejected,
    kCancelRejected
};
enum class AdapterState { kDisconnected, kConnected };
enum class AdapterResultCode : uint8_t {
    kOk = 0,
    kInvalidRequest,
    kNotFound,
    kAlreadyLoggedIn,
    kNotLoggedIn,
    kRuntimeUnavailable,
    kRuntimeConfigConflict,
    kRejected,
    kUnavailable,
    kTimeout,
};

struct AdapterResult {
    AdapterResultCode code{AdapterResultCode::kOk};
    uint32_t vendor_error_code{};
    std::string message;

    bool ok() const { return code == AdapterResultCode::kOk; }
};

using InitResult = AdapterResult;
using ShutdownResult = AdapterResult;
using LoginResult = AdapterResult;
using LogoutResult = AdapterResult;
using SubmitResult = AdapterResult;
using QuerySubmitResult = AdapterResult;

struct OrderRequest {
    uint64_t request_id{};
    std::string idempotency_key;
    uint64_t account_id{};
    std::string symbol;
    Side side{Side::kBuy};
    int64_t price_e4{};
    int64_t quantity{};
    AssetClass asset_class{AssetClass::kStock};
    Vendor vendor{Vendor::kMock};
    // Futures open/close semantics carried by ChildOrderMsg.position_flag:
    // 0=unspecified/open, 1=open, 2=close, 3=close-today.
    uint8_t position_flag{};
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
    OrderStatus status{OrderStatus::kUnreported};
    int64_t leaves_qty{};
    int64_t cum_qty{};
    int64_t avg_price_e4{};
    uint64_t last_report_seq{};
};
}  // namespace lumin::trade_gateway
