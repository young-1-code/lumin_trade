#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "trade_gateway/domain/domain.hpp"

namespace lumin::trade_gateway {

struct StockRuntimeConfig {
    Vendor vendor{Vendor::kMock};
    std::string sdk_version;
    std::string runtime_path;
    std::size_t callback_queue_capacity{4096};
};

struct StockLoginRequest {
    FundAccountKey account;
    uint64_t request_id{};
    std::string user_id;
    std::string password;
    std::string branch_id;
    std::string server;
    std::string auth_code;
    std::string trace_id;
};

struct StockOrderRequest {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string symbol;
    Side side{Side::kBuy};
    int64_t price_e4{};
    int64_t quantity{};
    std::string idempotency_key;
    std::string trace_id;
};

struct StockCancelRequest {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string trace_id;
};

struct StockOrderQueryRequest {
    FundAccountKey account;
    uint64_t query_id{};
    std::string trace_id;
};

struct StockOrderRecord {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string symbol;
    Side side{Side::kBuy};
    int64_t price_e4{};
    int64_t quantity{};
    int64_t filled_quantity{};
    uint8_t status{};
};

struct StockOrderPush {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    StockOrderRecord order;
    uint64_t report_seq{};
    uint32_t vendor_error_code{};
    std::string message;
};

struct StockTradePush {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string vendor_trade_id;
    int64_t price_e4{};
    int64_t quantity{};
    uint64_t report_seq{};
};

enum class StockQueryEventType : uint8_t { kStarted = 1, kItem = 2, kFinished = 3 };

struct StockQueryEvent {
    StockQueryEventType type{StockQueryEventType::kStarted};
    FundAccountKey account;
    uint64_t query_id{};
    StockOrderRecord order;
    AdapterResult result;
};

using StockOrderPushHandler = std::function<void(const StockOrderPush&)>;
using StockTradePushHandler = std::function<void(const StockTradePush&)>;
using StockQueryHandler = std::function<void(const StockQueryEvent&)>;

class IStockAdapter {
 public:
    virtual ~IStockAdapter() = default;
    virtual const FundAccountKey& account() const = 0;
    virtual AdapterState state() const = 0;
    virtual LoginResult login(const StockLoginRequest&) = 0;
    virtual LogoutResult logout() = 0;
    virtual SubmitResult place_order(const StockOrderRequest&) = 0;
    virtual SubmitResult cancel_order(const StockCancelRequest&) = 0;
    virtual QuerySubmitResult query_orders(const StockOrderQueryRequest&) = 0;
    virtual void set_order_push_handler(StockOrderPushHandler) = 0;
    virtual void set_trade_push_handler(StockTradePushHandler) = 0;
    virtual void set_query_handler(StockQueryHandler) = 0;
};

class IStockRuntime {
 public:
    virtual ~IStockRuntime() = default;
    virtual InitResult init(const StockRuntimeConfig&) = 0;
    virtual bool initialized() const = 0;
    virtual std::unique_ptr<IStockAdapter> create_adapter(const FundAccountKey&) = 0;
    virtual ShutdownResult shutdown() = 0;
};

// A deterministic in-process implementation used by unit and Shared IPC
// tests. It follows the same login/report/query contract as a real SDK.
class FakeStockRuntime final : public IStockRuntime {
 public:
    enum class PlaceMode { kAck, kReject, kFill, kPartialFill };
    InitResult init(const StockRuntimeConfig&) override;
    bool initialized() const override { return initialized_; }
    std::unique_ptr<IStockAdapter> create_adapter(const FundAccountKey&) override;
    ShutdownResult shutdown() override;
    uint64_t init_count() const { return init_count_; }
    void set_place_mode(PlaceMode mode) { place_mode_ = mode; }
    void set_cancel_rejected(bool value) { cancel_rejected_ = value; }

 private:
    bool initialized_{false};
    uint64_t init_count_{0};
    StockRuntimeConfig config_{};
    PlaceMode place_mode_{PlaceMode::kAck};
    bool cancel_rejected_{false};
};

}  // namespace lumin::trade_gateway
