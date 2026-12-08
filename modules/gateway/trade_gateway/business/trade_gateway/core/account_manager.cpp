#include "trade_gateway/core/account_manager.hpp"

#include <utility>

namespace lumin::trade_gateway {
namespace {

AdapterResult ok() { return AdapterResult{}; }
AdapterResult fail(AdapterResultCode code, std::string message = {})
{
    return AdapterResult{code, 0, std::move(message)};
}

uint16_t key(Vendor vendor) { return static_cast<uint16_t>(vendor); }

bool is_stock_vendor(Vendor vendor)
{
    return vendor == Vendor::kMock || vendor == Vendor::kLdp || vendor == Vendor::kAtp || vendor == Vendor::kMacli;
}

bool is_futures_vendor(Vendor vendor)
{
    return vendor == Vendor::kMock || vendor == Vendor::kCtp || vendor == Vendor::kYida;
}

}  // namespace

AdapterResult SdkRegistry::register_stock(Vendor vendor, std::shared_ptr<IStockRuntime> runtime)
{
    if (!runtime || !is_stock_vendor(vendor)) return fail(AdapterResultCode::kInvalidRequest, "invalid stock runtime");
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = stock_runtimes_.find(key(vendor));
    if (it != stock_runtimes_.end()) {
        return it->second == runtime ? ok() : fail(AdapterResultCode::kRuntimeConfigConflict, "stock runtime already registered");
    }
    stock_runtimes_.emplace(key(vendor), std::move(runtime));
    return ok();
}

AdapterResult SdkRegistry::register_futures(Vendor vendor, std::shared_ptr<IFuturesRuntime> runtime)
{
    if (!runtime || !is_futures_vendor(vendor)) return fail(AdapterResultCode::kInvalidRequest, "invalid futures runtime");
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = futures_runtimes_.find(key(vendor));
    if (it != futures_runtimes_.end()) {
        return it->second == runtime ? ok() : fail(AdapterResultCode::kRuntimeConfigConflict, "futures runtime already registered");
    }
    futures_runtimes_.emplace(key(vendor), std::move(runtime));
    return ok();
}

std::shared_ptr<IStockRuntime> SdkRegistry::stock(Vendor vendor) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = stock_runtimes_.find(key(vendor));
    return it == stock_runtimes_.end() ? nullptr : it->second;
}

std::shared_ptr<IFuturesRuntime> SdkRegistry::futures(Vendor vendor) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = futures_runtimes_.find(key(vendor));
    return it == futures_runtimes_.end() ? nullptr : it->second;
}

AdapterResult AccountAdapterManager::invalid_account(const char* message)
{
    return fail(AdapterResultCode::kInvalidRequest, message);
}

LoginResult AccountAdapterManager::login(const AccountLoginRequest& request)
{
    if (request.account.fund_account_id == 0) return invalid_account("fund account is required");
    if (request.account.asset_class == AssetClass::kStock && !is_stock_vendor(request.vendor))
        return invalid_account("vendor is not a stock SDK");
    if (request.account.asset_class == AssetClass::kFutures && !is_futures_vendor(request.vendor))
        return invalid_account("vendor is not a futures SDK");

    std::lock_guard<std::mutex> lock(mutex_);
    if (sessions_.find(request.account) != sessions_.end()) return fail(AdapterResultCode::kAlreadyLoggedIn);

    AccountSession session;
    session.account = request.account;
    session.vendor = request.vendor;
    session.sdk_version = request.sdk_version;

    if (request.account.asset_class == AssetClass::kStock) {
        const auto runtime = registry_->stock(request.vendor);
        if (!runtime) return fail(AdapterResultCode::kRuntimeUnavailable, "stock runtime is not registered");
        const auto version_it = stock_runtime_versions_.find(key(request.vendor));
        if (version_it != stock_runtime_versions_.end() && version_it->second != request.sdk_version)
            return fail(AdapterResultCode::kRuntimeConfigConflict, "stock runtime version conflict");
        StockRuntimeConfig config{request.vendor, request.sdk_version, request.runtime_path};
        const auto initialized = runtime->init(config);
        if (!initialized.ok()) return initialized;
        // Keep the process-level configuration visible even when account
        // login fails. This lets shutdown_unused_runtimes() release a runtime
        // that was initialized speculatively for a failed session.
        stock_runtime_versions_[key(request.vendor)] = request.sdk_version;
        session.stock_adapter = runtime->create_adapter(request.account);
        if (!session.stock_adapter) return fail(AdapterResultCode::kRuntimeUnavailable, "stock adapter creation failed");
        auto* adapter = session.stock_adapter.get();
        adapter->set_order_push_handler([this](const StockOrderPush& push) {
            if (stock_order_sink_) stock_order_sink_(push);
        });
        adapter->set_trade_push_handler([this](const StockTradePush& push) {
            if (stock_trade_sink_) stock_trade_sink_(push);
        });
        adapter->set_query_handler([this](const StockQueryEvent& event) {
            if (stock_query_sink_) stock_query_sink_(event);
        });
        StockLoginRequest login = request.stock;
        login.account = request.account;
        login.request_id = request.request_id;
        login.trace_id = request.trace_id;
        const auto logged_in = adapter->login(login);
        if (!logged_in.ok()) return logged_in;
        session.state = AdapterState::kConnected;
    } else {
        const auto runtime = registry_->futures(request.vendor);
        if (!runtime) return fail(AdapterResultCode::kRuntimeUnavailable, "futures runtime is not registered");
        const auto version_it = futures_runtime_versions_.find(key(request.vendor));
        if (version_it != futures_runtime_versions_.end() && version_it->second != request.sdk_version)
            return fail(AdapterResultCode::kRuntimeConfigConflict, "futures runtime version conflict");
        FuturesRuntimeConfig config{request.vendor, request.sdk_version, request.runtime_path};
        const auto initialized = runtime->init(config);
        if (!initialized.ok()) return initialized;
        futures_runtime_versions_[key(request.vendor)] = request.sdk_version;
        session.futures_adapter = runtime->create_adapter(request.account);
        if (!session.futures_adapter) return fail(AdapterResultCode::kRuntimeUnavailable, "futures adapter creation failed");
        auto* adapter = session.futures_adapter.get();
        adapter->set_order_push_handler([this](const FuturesOrderPush& push) {
            if (futures_order_sink_) futures_order_sink_(push);
        });
        adapter->set_trade_push_handler([this](const FuturesTradePush& push) {
            if (futures_trade_sink_) futures_trade_sink_(push);
        });
        adapter->set_query_handler([this](const FuturesQueryEvent& event) {
            if (futures_query_sink_) futures_query_sink_(event);
        });
        FuturesLoginRequest login = request.futures;
        login.account = request.account;
        login.request_id = request.request_id;
        login.trace_id = request.trace_id;
        const auto logged_in = adapter->login(login);
        if (!logged_in.ok()) return logged_in;
        session.state = AdapterState::kConnected;
    }

    sessions_.emplace(request.account, std::move(session));
    return ok();
}

LogoutResult AccountAdapterManager::logout(const FundAccountKey& account)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(account);
    if (it == sessions_.end()) return fail(AdapterResultCode::kNotFound);
    auto& session = it->second;
    const auto result = session.stock_adapter ? session.stock_adapter->logout() : session.futures_adapter->logout();
    if (!result.ok()) return result;
    sessions_.erase(it);
    return result;
}

ShutdownResult AccountAdapterManager::logout_all()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        auto& session = it->second;
        const auto result = session.stock_adapter ? session.stock_adapter->logout() : session.futures_adapter->logout();
        if (!result.ok()) return result;
        it = sessions_.erase(it);
    }
    return ok();
}

ShutdownResult AccountAdapterManager::shutdown_unused_runtimes()
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto entry_it = stock_runtime_versions_.begin(); entry_it != stock_runtime_versions_.end();) {
        const auto entry = *entry_it;
        bool used = false;
        for (const auto& session : sessions_) {
            if (session.second.account.asset_class == AssetClass::kStock && key(session.second.vendor) == entry.first) {
                used = true;
                break;
            }
        }
        if (!used) {
            const auto runtime = registry_->stock(static_cast<Vendor>(entry.first));
            if (runtime && runtime->initialized()) {
                const auto result = runtime->shutdown();
                if (!result.ok()) return result;
            }
            entry_it = stock_runtime_versions_.erase(entry_it);
            continue;
        }
        ++entry_it;
    }
    for (auto entry_it = futures_runtime_versions_.begin(); entry_it != futures_runtime_versions_.end();) {
        const auto entry = *entry_it;
        bool used = false;
        for (const auto& session : sessions_) {
            if (session.second.account.asset_class == AssetClass::kFutures && key(session.second.vendor) == entry.first) {
                used = true;
                break;
            }
        }
        if (!used) {
            const auto runtime = registry_->futures(static_cast<Vendor>(entry.first));
            if (runtime && runtime->initialized()) {
                const auto result = runtime->shutdown();
                if (!result.ok()) return result;
            }
            entry_it = futures_runtime_versions_.erase(entry_it);
            continue;
        }
        ++entry_it;
    }
    return ok();
}

SubmitResult AccountAdapterManager::place_order(const StockOrderRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.stock_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.stock_adapter->place_order(request);
}

SubmitResult AccountAdapterManager::cancel_order(const StockCancelRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.stock_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.stock_adapter->cancel_order(request);
}

QuerySubmitResult AccountAdapterManager::query_orders(const StockOrderQueryRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.stock_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.stock_adapter->query_orders(request);
}

SubmitResult AccountAdapterManager::place_order(const FuturesOrderRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.futures_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.futures_adapter->place_order(request);
}

SubmitResult AccountAdapterManager::cancel_order(const FuturesCancelRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.futures_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.futures_adapter->cancel_order(request);
}

QuerySubmitResult AccountAdapterManager::query_orders(const FuturesOrderQueryRequest& request)
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(request.account);
    if (it == sessions_.end() || !it->second.futures_adapter) return fail(AdapterResultCode::kNotLoggedIn);
    return it->second.futures_adapter->query_orders(request);
}

const AccountSession* AccountAdapterManager::find(const FundAccountKey& account) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = sessions_.find(account);
    return it == sessions_.end() ? nullptr : &it->second;
}

std::size_t AccountAdapterManager::session_count() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return sessions_.size();
}

bool AccountAdapterManager::runtime_initialized(AssetClass asset_class, Vendor vendor) const
{
    if (asset_class == AssetClass::kStock) {
        const auto runtime = registry_->stock(vendor);
        return runtime != nullptr && runtime->initialized();
    }
    const auto runtime = registry_->futures(vendor);
    return runtime != nullptr && runtime->initialized();
}

}  // namespace lumin::trade_gateway
