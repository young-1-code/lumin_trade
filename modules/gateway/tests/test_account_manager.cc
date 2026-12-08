#include "trade_gateway/core/account_manager.hpp"

#include <cassert>
#include <memory>
#include <string>
#include <vector>

using namespace lumin::trade_gateway;

namespace {

AccountLoginRequest stock_login(FundAccountKey account, uint64_t request_id)
{
    AccountLoginRequest request;
    request.account = account;
    request.vendor = Vendor::kLdp;
    request.request_id = request_id;
    request.sdk_version = "fake-ldp-v1";
    request.stock.account = account;
    request.stock.user_id = "operator-" + std::to_string(account.fund_account_id);
    request.stock.password = "secret";
    return request;
}

AccountLoginRequest futures_login(FundAccountKey account, uint64_t request_id)
{
    AccountLoginRequest request;
    request.account = account;
    request.vendor = Vendor::kCtp;
    request.request_id = request_id;
    request.sdk_version = "fake-ctp-v1";
    request.futures.account = account;
    request.futures.user_id = "operator-" + std::to_string(account.fund_account_id);
    request.futures.password = "secret";
    return request;
}

void test_multiple_stock_accounts_share_one_runtime()
{
    auto runtime = std::make_shared<FakeStockRuntime>();
    AccountAdapterManager manager;
    assert(manager.register_stock_runtime(Vendor::kLdp, runtime).ok());

    const FundAccountKey first{AssetClass::kStock, 1001};
    const FundAccountKey second{AssetClass::kStock, 1002};
    assert(manager.login(stock_login(first, 1)).ok());
    assert(manager.login(stock_login(second, 2)).ok());
    assert(runtime->init_count() == 1);
    assert(manager.session_count() == 2);
    assert(manager.login(stock_login(first, 3)).code == AdapterResultCode::kAlreadyLoggedIn);

    std::vector<StockOrderPush> order_pushes;
    std::vector<StockQueryEvent> query_events;
    manager.set_stock_order_sink([&](const StockOrderPush& push) { order_pushes.push_back(push); });
    manager.set_stock_query_sink([&](const StockQueryEvent& event) { query_events.push_back(event); });

    StockOrderRequest order;
    order.account = first;
    order.internal_order_id = 9001;
    order.symbol = "600000";
    order.side = Side::kBuy;
    order.price_e4 = 100000;
    order.quantity = 100;
    assert(manager.place_order(order).ok());
    assert(order_pushes.size() == 1);
    assert(order_pushes.front().account == first);

    StockOrderRequest second_order = order;
    second_order.account = second;
    second_order.internal_order_id = 9002;
    assert(manager.place_order(second_order).ok());
    assert(order_pushes.size() == 2);
    assert(order_pushes.back().account == second);

    StockOrderQueryRequest query{first, 77, {}};
    assert(manager.query_orders(query).ok());
    assert(query_events.size() == 3);
    assert(query_events.front().type == StockQueryEventType::kStarted);
    assert(query_events[1].type == StockQueryEventType::kItem);
    assert(query_events.back().type == StockQueryEventType::kFinished);

    assert(manager.logout(first).ok());
    assert(manager.session_count() == 1);
    assert(manager.runtime_initialized(AssetClass::kStock, Vendor::kLdp));
    assert(manager.logout(second).ok());
    assert(manager.shutdown_unused_runtimes().ok());
    assert(!runtime->initialized());
}

void test_runtime_configuration_is_stable_until_shutdown()
{
    auto runtime = std::make_shared<FakeStockRuntime>();
    AccountAdapterManager manager;
    assert(manager.register_stock_runtime(Vendor::kMock, runtime).ok());

    auto first = stock_login(FundAccountKey{AssetClass::kStock, 1101}, 1);
    first.vendor = Vendor::kMock;
    first.sdk_version = "fake-stock-v1";
    first.runtime_path = "/opt/fake-stock-v1";
    assert(manager.login(first).ok());

    auto same = stock_login(FundAccountKey{AssetClass::kStock, 1102}, 2);
    same.vendor = Vendor::kMock;
    same.sdk_version = first.sdk_version;
    same.runtime_path = first.runtime_path;
    assert(manager.login(same).ok());
    assert(runtime->init_count() == 1);

    auto version_conflict = stock_login(FundAccountKey{AssetClass::kStock, 1103}, 3);
    version_conflict.vendor = Vendor::kMock;
    version_conflict.sdk_version = "fake-stock-v2";
    version_conflict.runtime_path = first.runtime_path;
    assert(manager.login(version_conflict).code == AdapterResultCode::kRuntimeConfigConflict);

    auto path_conflict = stock_login(FundAccountKey{AssetClass::kStock, 1104}, 4);
    path_conflict.vendor = Vendor::kMock;
    path_conflict.sdk_version = first.sdk_version;
    path_conflict.runtime_path = "/opt/fake-stock-v2";
    assert(manager.login(path_conflict).code == AdapterResultCode::kRuntimeConfigConflict);

    assert(manager.logout_all().ok());
    assert(manager.shutdown_unused_runtimes().ok());
    assert(!runtime->initialized());

    auto after_shutdown = stock_login(FundAccountKey{AssetClass::kStock, 1105}, 5);
    after_shutdown.vendor = Vendor::kMock;
    after_shutdown.sdk_version = "fake-stock-v2";
    after_shutdown.runtime_path = "/opt/fake-stock-v2";
    assert(manager.login(after_shutdown).ok());
    assert(runtime->init_count() == 2);
    assert(manager.logout(after_shutdown.account).ok());
    assert(manager.shutdown_unused_runtimes().ok());
}

void test_failed_login_does_not_pin_runtime()
{
    auto runtime = std::make_shared<FakeStockRuntime>();
    AccountAdapterManager manager;
    assert(manager.register_stock_runtime(Vendor::kMock, runtime).ok());

    auto failed = stock_login(FundAccountKey{AssetClass::kStock, 1201}, 1);
    failed.vendor = Vendor::kMock;
    failed.stock.password.clear();
    assert(manager.login(failed).code == AdapterResultCode::kInvalidRequest);
    assert(runtime->initialized());
    assert(manager.session_count() == 0);
    assert(manager.shutdown_unused_runtimes().ok());
    assert(!runtime->initialized());

    auto recovered = stock_login(FundAccountKey{AssetClass::kStock, 1202}, 2);
    recovered.vendor = Vendor::kMock;
    recovered.sdk_version = "fake-stock-after-failure";
    assert(manager.login(recovered).ok());
    assert(manager.logout(recovered.account).ok());
    assert(manager.shutdown_unused_runtimes().ok());
}

void test_futures_account_routes_futures_contract_fields()
{
    auto runtime = std::make_shared<FakeFuturesRuntime>();
    AccountAdapterManager manager;
    assert(manager.register_futures_runtime(Vendor::kCtp, runtime).ok());

    const FundAccountKey account{AssetClass::kFutures, 2001};
    assert(manager.login(futures_login(account, 1)).ok());

    std::vector<FuturesOrderPush> pushes;
    manager.set_futures_order_sink([&](const FuturesOrderPush& push) { pushes.push_back(push); });

    FuturesOrderRequest order;
    order.account = account;
    order.internal_order_id = 8001;
    order.contract = "IF2412";
    order.side = Side::kSell;
    order.offset = FuturesOffset::kCloseToday;
    order.price_e4 = 350000;
    order.quantity = 2;
    assert(manager.place_order(order).ok());
    assert(pushes.size() == 1);
    assert(pushes.front().account == account);
    assert(pushes.front().order.offset == FuturesOffset::kCloseToday);
    assert(manager.cancel_order(FuturesCancelRequest{account, order.internal_order_id, {}, {}}).ok());
    assert(pushes.size() == 2);
    assert(manager.logout(account).ok());
}

}  // namespace

int main()
{
    test_multiple_stock_accounts_share_one_runtime();
    test_runtime_configuration_is_stable_until_shutdown();
    test_failed_login_does_not_pin_runtime();
    test_futures_account_routes_futures_contract_fields();
    return 0;
}
