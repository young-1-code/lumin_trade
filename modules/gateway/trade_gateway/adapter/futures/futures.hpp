#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "trade_gateway/domain/domain.hpp"

namespace lumin::trade_gateway {

struct FuturesRuntimeConfig {
    Vendor vendor{Vendor::kMock};
    std::string sdk_version;
    std::string runtime_path;
    std::size_t callback_queue_capacity{4096};
};

struct FuturesLoginRequest {
    FundAccountKey account;
    uint64_t request_id{};
    std::string user_id;
    std::string password;
    std::string broker_id;
    std::string server;
    std::string auth_code;
    std::string trace_id;
};

enum class FuturesOffset : uint8_t { kOpen = 1, kClose = 2, kCloseToday = 3, kCloseYesterday = 4 };
enum class FuturesHedge : uint8_t { kSpeculation = 1, kArbitrage = 2, kHedge = 3 };

struct FuturesOrderRequest {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string contract;
    Side side{Side::kBuy};
    FuturesOffset offset{FuturesOffset::kOpen};
    FuturesHedge hedge{FuturesHedge::kSpeculation};
    int64_t price_e4{};
    int64_t quantity{};
    std::string idempotency_key;
    std::string trace_id;
};

struct FuturesCancelRequest {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string trace_id;
};

struct FuturesOrderQueryRequest {
    FundAccountKey account;
    uint64_t query_id{};
    std::string trace_id;
};

struct FuturesOrderRecord {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string contract;
    Side side{Side::kBuy};
    FuturesOffset offset{FuturesOffset::kOpen};
    int64_t price_e4{};
    int64_t quantity{};
    int64_t filled_quantity{};
    uint8_t status{};
};

struct FuturesOrderPush {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    FuturesOrderRecord order;
    uint64_t report_seq{};
    uint32_t vendor_error_code{};
    std::string message;
};

struct FuturesTradePush {
    FundAccountKey account;
    uint64_t internal_order_id{};
    std::string vendor_order_id;
    std::string vendor_trade_id;
    int64_t price_e4{};
    int64_t quantity{};
    uint64_t report_seq{};
};

enum class FuturesQueryEventType : uint8_t { kStarted = 1, kItem = 2, kFinished = 3 };

struct FuturesQueryEvent {
    FuturesQueryEventType type{FuturesQueryEventType::kStarted};
    FundAccountKey account;
    uint64_t query_id{};
    FuturesOrderRecord order;
    AdapterResult result;
};

using FuturesOrderPushHandler = std::function<void(const FuturesOrderPush&)>;
using FuturesTradePushHandler = std::function<void(const FuturesTradePush&)>;
using FuturesQueryHandler = std::function<void(const FuturesQueryEvent&)>;

class IFuturesAdapter {
 public:
    virtual ~IFuturesAdapter() = default;
    virtual const FundAccountKey& account() const = 0;
    virtual AdapterState state() const = 0;
    virtual LoginResult login(const FuturesLoginRequest&) = 0;
    virtual LogoutResult logout() = 0;
    virtual SubmitResult place_order(const FuturesOrderRequest&) = 0;
    virtual SubmitResult cancel_order(const FuturesCancelRequest&) = 0;
    virtual QuerySubmitResult query_orders(const FuturesOrderQueryRequest&) = 0;
    virtual void set_order_push_handler(FuturesOrderPushHandler) = 0;
    virtual void set_trade_push_handler(FuturesTradePushHandler) = 0;
    virtual void set_query_handler(FuturesQueryHandler) = 0;
};

class IFuturesRuntime {
 public:
    virtual ~IFuturesRuntime() = default;
    virtual InitResult init(const FuturesRuntimeConfig&) = 0;
    virtual bool initialized() const = 0;
    virtual std::unique_ptr<IFuturesAdapter> create_adapter(const FundAccountKey&) = 0;
    virtual ShutdownResult shutdown() = 0;
};

class FakeFuturesRuntime final : public IFuturesRuntime {
 public:
    InitResult init(const FuturesRuntimeConfig&) override;
    bool initialized() const override { return initialized_; }
    std::unique_ptr<IFuturesAdapter> create_adapter(const FundAccountKey&) override;
    ShutdownResult shutdown() override;
    uint64_t init_count() const { return init_count_; }

 private:
    bool initialized_{false};
    uint64_t init_count_{0};
    FuturesRuntimeConfig config_{};
};

}  // namespace lumin::trade_gateway
