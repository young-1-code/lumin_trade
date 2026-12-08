#include "trade_gateway/trade_gateway.hpp"

#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "lumin/redis/redis_cache.hpp"

using namespace lumin::trade_gateway;

namespace {

class MemoryRedis final : public lumin::redis::Client {
 public:
    bool get(std::string_view key, std::string& value) override
    {
        const auto i = values.find(std::string(key));
        if (i == values.end()) return false;
        value = i->second;
        return true;
    }
    bool set(std::string_view key, std::string_view value) override
    {
        ++set_calls;
        values[std::string(key)] = std::string(value);
        return true;
    }
    bool del(std::string_view key) override { return values.erase(std::string(key)) != 0; }
    bool exists(std::string_view key) override { return values.find(std::string(key)) != values.end(); }
    bool incr(std::string_view key, std::int64_t delta, std::int64_t& value) override
    {
        std::int64_t old = 0;
        const auto i = values.find(std::string(key));
        if (i != values.end()) old = std::stoll(i->second);
        value = old + delta;
        values[std::string(key)] = std::to_string(value);
        return true;
    }
    bool expire(std::string_view, std::int64_t) override { return true; }
    std::int64_t ttl(std::string_view) override { return -1; }
    std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) override
    {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto& entry : values) {
            if (entry.first.rfind(prefix, 0) == 0) result.push_back(entry);
        }
        return result;
    }
    bool scan_checked(std::string_view prefix,
                      std::vector<std::pair<std::string, std::string>>& out) override
    {
        if (scan_fails) {
            out.clear();
            return false;
        }
        out = scan(prefix);
        return true;
    }
    bool hget(std::string_view, std::string_view, std::string&) override { return false; }
    bool hset(std::string_view, std::string_view, std::string_view) override { return false; }
    bool hdel(std::string_view, std::string_view) override { return false; }
    bool hexists(std::string_view, std::string_view) override { return false; }
    bool hgetall(std::string_view, std::vector<std::pair<std::string, std::string>>&) override { return false; }
    bool hincrby(std::string_view, std::string_view, std::int64_t, std::int64_t&) override { return false; }

    std::unordered_map<std::string, std::string> values;
    bool scan_fails = false;
    unsigned set_calls = 0;
};

OrderRequest request(const char* key)
{
    OrderRequest result;
    result.request_id = 1;
    result.idempotency_key = key;
    result.account_id = 7;
    result.symbol = "600000";
    result.side = Side::kBuy;
    result.price_e4 = 100000;
    result.quantity = 100;
    result.vendor = Vendor::kMock;
    result.asset_class = AssetClass::kStock;
    return result;
}

std::shared_ptr<AccountAdapterManager> manager_for(
    std::shared_ptr<FakeStockRuntime>& runtime,
    FakeStockRuntime::PlaceMode mode = FakeStockRuntime::PlaceMode::kAck,
    bool cancel_rejected = false)
{
    runtime = std::make_shared<FakeStockRuntime>();
    runtime->set_place_mode(mode);
    runtime->set_cancel_rejected(cancel_rejected);
    auto manager = std::make_shared<AccountAdapterManager>();
    assert(manager->register_stock_runtime(Vendor::kMock, runtime).ok());
    AccountLoginRequest login;
    login.account = {AssetClass::kStock, 7};
    login.vendor = Vendor::kMock;
    login.sdk_version = "fake-mock-v1";
    login.stock.account = login.account;
    login.stock.user_id = "test";
    login.stock.password = "secret";
    assert(manager->login(login).ok());
    return manager;
}

void test_report_sequence_is_global_across_accounts_and_asset_classes()
{
    auto stock_runtime = std::make_shared<FakeStockRuntime>();
    auto futures_runtime = std::make_shared<FakeFuturesRuntime>();
    auto manager = std::make_shared<AccountAdapterManager>();
    assert(manager->register_stock_runtime(Vendor::kMock, stock_runtime).ok());
    assert(manager->register_futures_runtime(Vendor::kMock, futures_runtime).ok());

    AccountLoginRequest stock;
    stock.account = {AssetClass::kStock, 71};
    stock.vendor = Vendor::kMock;
    stock.sdk_version = "fake-stock-v1";
    stock.stock.account = stock.account;
    stock.stock.user_id = "stock-user";
    stock.stock.password = "secret";
    assert(manager->login(stock).ok());

    AccountLoginRequest futures;
    futures.account = {AssetClass::kFutures, 72};
    futures.vendor = Vendor::kMock;
    futures.sdk_version = "fake-futures-v1";
    futures.futures.account = futures.account;
    futures.futures.user_id = "futures-user";
    futures.futures.password = "secret";
    assert(manager->login(futures).ok());

    GatewayCore gateway(manager);
    auto stock_order = request("global-stock");
    stock_order.account_id = 71;
    assert(gateway.place(stock_order) == 1);

    auto futures_order = request("global-futures");
    futures_order.account_id = 72;
    futures_order.asset_class = AssetClass::kFutures;
    futures_order.symbol = "IF2412";
    assert(gateway.place(futures_order) == 2);

    assert(gateway.reports().size() == 2);
    assert(gateway.reports()[0].report_seq == 1);
    assert(gateway.reports()[1].report_seq == 2);
    assert(gateway.find(1)->status == OrderStatus::kReported);
    assert(gateway.find(2)->status == OrderStatus::kReported);
}

void test_redis_recovery_and_idempotency()
{
    MemoryRedis redis;
    uint64_t id = 0;
    {
        lumin::redis::RedisCache cache(redis, "lumin:gateway:");
        auto store = std::make_shared<RedisStateStore>(cache);
        std::shared_ptr<FakeStockRuntime> runtime;
        auto manager = manager_for(runtime);
        GatewayCore gateway(manager, store);
        id = gateway.place(request("persisted"));
        assert(id == 1);
        assert(gateway.find(id)->status == OrderStatus::kReported);
    }
    {
        lumin::redis::RedisCache cache(redis, "lumin:gateway:");
        auto store = std::make_shared<RedisStateStore>(cache);
        std::shared_ptr<FakeStockRuntime> runtime;
        auto manager = manager_for(runtime);
        GatewayCore gateway(manager, store);
        assert(gateway.persistence_healthy());
        assert(gateway.idempotent_result(7, "persisted") == id);
        assert(gateway.place(request("persisted")) == id);
        assert(gateway.place(request("next")) == 2);
    }
}

void test_corrupt_state_is_read_only()
{
    MemoryRedis redis;
    redis.values["lumin:gateway:state"] = "corrupt";
    lumin::redis::RedisCache cache(redis, "lumin:gateway:");
    auto store = std::make_shared<RedisStateStore>(cache);
    std::shared_ptr<FakeStockRuntime> runtime;
    auto manager = manager_for(runtime);
    GatewayCore gateway(manager, store);
    assert(!gateway.persistence_healthy());
    assert(gateway.place(request("blocked")) == 0);
}

void test_fill_cancel_and_risk_paths()
{
    std::shared_ptr<FakeStockRuntime> fill_runtime;
    auto fill_manager = manager_for(fill_runtime, FakeStockRuntime::PlaceMode::kFill);
    GatewayCore filled(fill_manager);
    const auto filled_id = filled.place(request("fill"));
    assert(filled.find(filled_id)->status == OrderStatus::kFilled);
    assert(filled.find(filled_id)->cum_qty == 100);

    std::shared_ptr<FakeStockRuntime> partial_runtime;
    auto partial_manager = manager_for(partial_runtime, FakeStockRuntime::PlaceMode::kPartialFill);
    GatewayCore partial(partial_manager);
    const auto partial_id = partial.place(request("partial"));
    assert(partial.find(partial_id)->status == OrderStatus::kPartFilled);
    assert(partial.find(partial_id)->cum_qty == 50);
    assert(partial.cancel(partial_id));
    assert(partial.find(partial_id)->status == OrderStatus::kPartFilledCancel);

    auto risk = std::make_shared<BasicRiskChecker>();
    risk->set_kill_switch(true);
    std::shared_ptr<FakeStockRuntime> risk_runtime;
    auto risk_manager = manager_for(risk_runtime);
    GatewayCore rejected(risk_manager, std::make_shared<MemoryStateStore>(), risk);
    const auto rejected_id = rejected.place(request("risk"));
    assert(rejected.find(rejected_id)->status == OrderStatus::kRejected);
}

void test_cancel_rejection_and_report_sequence()
{
    std::shared_ptr<FakeStockRuntime> runtime;
    auto manager = manager_for(runtime, FakeStockRuntime::PlaceMode::kAck, true);
    GatewayCore gateway(manager);
    const auto id = gateway.place(request("cancel-reject"));
    assert(gateway.cancel(id));
    assert(gateway.find(id)->status == OrderStatus::kCancelRejected);
    assert(gateway.allocate_report_seq() != 0);
}

}  // namespace

int main()
{
    test_redis_recovery_and_idempotency();
    test_corrupt_state_is_read_only();
    test_fill_cancel_and_risk_paths();
    test_cancel_rejection_and_report_sequence();
    test_report_sequence_is_global_across_accounts_and_asset_classes();
    return 0;
}
