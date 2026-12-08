#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "trade_gateway/adapter/futures/futures.hpp"
#include "trade_gateway/adapter/stock/stock.hpp"

namespace lumin::trade_gateway {

struct AccountLoginRequest {
    FundAccountKey account;
    Vendor vendor{Vendor::kMock};
    uint64_t request_id{};
    std::string sdk_version;
    std::string runtime_path;
    std::string trace_id;
    StockLoginRequest stock;
    FuturesLoginRequest futures;
};

struct AccountSession {
    FundAccountKey account;
    Vendor vendor{Vendor::kMock};
    AdapterState state{AdapterState::kDisconnected};
    std::string sdk_version;
    std::unique_ptr<IStockAdapter> stock_adapter;
    std::unique_ptr<IFuturesAdapter> futures_adapter;

    AccountSession() = default;
    AccountSession(AccountSession&&) noexcept = default;
    AccountSession& operator=(AccountSession&&) noexcept = default;
    AccountSession(const AccountSession&) = delete;
    AccountSession& operator=(const AccountSession&) = delete;
};

using StockOrderSink = std::function<void(const StockOrderPush&)>;
using StockTradeSink = std::function<void(const StockTradePush&)>;
using StockQuerySink = std::function<void(const StockQueryEvent&)>;
using FuturesOrderSink = std::function<void(const FuturesOrderPush&)>;
using FuturesTradeSink = std::function<void(const FuturesTradePush&)>;
using FuturesQuerySink = std::function<void(const FuturesQueryEvent&)>;

// SdkRegistry owns process-level Runtime objects. It deliberately does not
// know credentials or account sessions; those belong to AccountAdapterManager.
class SdkRegistry {
 public:
    AdapterResult register_stock(Vendor, std::shared_ptr<IStockRuntime>);
    AdapterResult register_futures(Vendor, std::shared_ptr<IFuturesRuntime>);
    std::shared_ptr<IStockRuntime> stock(Vendor) const;
    std::shared_ptr<IFuturesRuntime> futures(Vendor) const;

 private:
    mutable std::mutex mutex_;
    std::unordered_map<uint16_t, std::shared_ptr<IStockRuntime>> stock_runtimes_;
    std::unordered_map<uint16_t, std::shared_ptr<IFuturesRuntime>> futures_runtimes_;
};

class AccountAdapterManager {
 public:
    explicit AccountAdapterManager(std::shared_ptr<SdkRegistry> registry = std::make_shared<SdkRegistry>())
        : registry_(std::move(registry))
    {}

    AdapterResult register_stock_runtime(Vendor vendor, std::shared_ptr<IStockRuntime> runtime)
    {
        return registry_->register_stock(vendor, std::move(runtime));
    }
    AdapterResult register_futures_runtime(Vendor vendor, std::shared_ptr<IFuturesRuntime> runtime)
    {
        return registry_->register_futures(vendor, std::move(runtime));
    }

    LoginResult login(const AccountLoginRequest&);
    LogoutResult logout(const FundAccountKey&);
    ShutdownResult logout_all();
    ShutdownResult shutdown_unused_runtimes();

    SubmitResult place_order(const StockOrderRequest&);
    SubmitResult cancel_order(const StockCancelRequest&);
    QuerySubmitResult query_orders(const StockOrderQueryRequest&);
    SubmitResult place_order(const FuturesOrderRequest&);
    SubmitResult cancel_order(const FuturesCancelRequest&);
    QuerySubmitResult query_orders(const FuturesOrderQueryRequest&);

    const AccountSession* find(const FundAccountKey&) const;
    std::size_t session_count() const;
    bool runtime_initialized(AssetClass, Vendor) const;

    void set_stock_order_sink(StockOrderSink sink) { stock_order_sink_ = std::move(sink); }
    void set_stock_trade_sink(StockTradeSink sink) { stock_trade_sink_ = std::move(sink); }
    void set_stock_query_sink(StockQuerySink sink) { stock_query_sink_ = std::move(sink); }
    void set_futures_order_sink(FuturesOrderSink sink) { futures_order_sink_ = std::move(sink); }
    void set_futures_trade_sink(FuturesTradeSink sink) { futures_trade_sink_ = std::move(sink); }
    void set_futures_query_sink(FuturesQuerySink sink) { futures_query_sink_ = std::move(sink); }

 private:
    static AdapterResult invalid_account(const char* message);
    std::shared_ptr<SdkRegistry> registry_;
    mutable std::mutex mutex_;
    std::unordered_map<FundAccountKey, AccountSession, FundAccountKeyHash> sessions_;
    std::unordered_map<uint16_t, std::string> stock_runtime_versions_;
    std::unordered_map<uint16_t, std::string> futures_runtime_versions_;
    StockOrderSink stock_order_sink_;
    StockTradeSink stock_trade_sink_;
    StockQuerySink stock_query_sink_;
    FuturesOrderSink futures_order_sink_;
    FuturesTradeSink futures_trade_sink_;
    FuturesQuerySink futures_query_sink_;
};

}  // namespace lumin::trade_gateway
