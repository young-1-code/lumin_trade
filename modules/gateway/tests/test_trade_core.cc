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

class ManualAdapter final : public ITradingAdapter {
 public:
    void start() override { state_ = AdapterState::kConnected; }
    void stop() override { state_ = AdapterState::kDisconnected; }
    AdapterState state() const override { return state_; }
    SendResult place(const OrderRequest&, uint64_t) override { return SendResult::kAccepted; }
    SendResult cancel(uint64_t) override { return SendResult::kAccepted; }
    void set_report_sink(ReportSink sink) override { sink_ = std::move(sink); }
    void emit(ExecutionReport report) { if (sink_) sink_(report); }

 private:
    AdapterState state_{AdapterState::kDisconnected};
    ReportSink sink_;
};

class FailNextStateStore final : public IStateStore {
 public:
    bool load(StateSnapshot& value) override { value = snapshot; return true; }
    bool commit(const StateSnapshot& value) override {
        if (fail_next) { fail_next = false; return false; }
        snapshot = value;
        return true;
    }
    StateSnapshot snapshot;
    bool fail_next = false;
};

static OrderRequest request(const char* key)
{
    return OrderRequest{1, key, 7, "600000", Side::kBuy, 100000, 100};
}

void test_redis_recovery()
{
    MemoryRedis redis;
    uint64_t id = 0;
    {
        lumin::redis::RedisCache cache(redis, "lumin:gateway:");
        auto store = std::make_shared<RedisStateStore>(cache);
        auto adapter = std::make_shared<MockAdapter>();
        GatewayCore gateway(adapter, store);
        gateway.start();
        id = gateway.place(request("persisted"));
        assert(id == 1);
        assert(gateway.find(id)->status == OrderStatus::kReported);
    }
    {
        lumin::redis::RedisCache cache(redis, "lumin:gateway:");
        auto store = std::make_shared<RedisStateStore>(cache);
        auto adapter = std::make_shared<MockAdapter>();
        GatewayCore gateway(adapter, store);
        assert(gateway.persistence_healthy());
        assert(gateway.idempotent_result(7, "persisted") == id);
        assert(gateway.find(id) != nullptr);
        assert(gateway.find(id)->status == OrderStatus::kReported);
        assert(gateway.place(request("persisted")) == id);
        const auto next = gateway.place(request("next"));
        assert(next == 2);
    }
}

void test_corrupt_redis_state_is_read_only()
{
    MemoryRedis redis;
    redis.values["lumin:gateway:state"] = "corrupt";
    lumin::redis::RedisCache cache(redis, "lumin:gateway:");
    auto store = std::make_shared<RedisStateStore>(cache);
    auto adapter = std::make_shared<MockAdapter>();
    GatewayCore gateway(adapter, store);
    gateway.start();
    assert(!gateway.persistence_healthy());
    assert(gateway.place(request("blocked")) == 0);
    assert(adapter->state() == AdapterState::kDisconnected);
}

void test_redis_scan_failure_is_not_empty_state()
{
    MemoryRedis redis;
    redis.scan_fails = true;
    lumin::redis::RedisCache cache(redis, "lumin:gateway:");
    assert(!cache.durable_load_ok());
    assert(!cache.initial_scan_ok());
    auto store = std::make_shared<RedisStateStore>(cache);
    auto adapter = std::make_shared<MockAdapter>();
    GatewayCore gateway(adapter, store);
    gateway.start();
    assert(!gateway.persistence_healthy());
    assert(adapter->state() == AdapterState::kDisconnected);
    assert(gateway.place(request("scan-failed")) == 0);
    assert(!store->commit(StateSnapshot{}));
    assert(redis.set_calls == 0);
}

void test_memory_store_restart_preserves_order_and_sequence()
{
    auto store = std::make_shared<MemoryStateStore>();
    uint64_t order_id = 0;
    {
        auto adapter = std::make_shared<MockAdapter>();
        GatewayCore gateway(adapter, store);
        gateway.start();
        order_id = gateway.place(request("memory-restart"));
        assert(order_id == 1);
        assert(gateway.find(order_id) != nullptr);
        assert(gateway.find(order_id)->status == OrderStatus::kReported);
        // The ACK consumed sequence 1; this explicit gateway-side sequence
        // reservation must survive the next process instance as well.
        assert(gateway.allocate_report_seq() == 2);
    }
    {
        auto adapter = std::make_shared<MockAdapter>();
        GatewayCore gateway(adapter, store);
        assert(gateway.persistence_healthy());
        assert(gateway.idempotent_result(7, "memory-restart") == order_id);
        assert(gateway.find(order_id) != nullptr);
        assert(gateway.find(order_id)->status == OrderStatus::kReported);
        assert(gateway.place(request("memory-restart")) == order_id);
        assert(gateway.allocate_report_seq() == 3);
    }
}

void test_unknown_report_commit_failure_does_not_persist_dedup_marker()
{
    auto store = std::make_shared<FailNextStateStore>();
    auto adapter = std::make_shared<ManualAdapter>();
    GatewayCore gateway(adapter, store);
    gateway.start();
    assert(gateway.place(request("manual")) == 1);
    store->fail_next = true;
    adapter->emit({ReportType::kAck, 9001, 7, 100000, 1, 0, {}});
    assert(!gateway.persistence_healthy());
    assert(store->snapshot.processed_reports.empty());
}

void test_cancel_rejection_keeps_order_live_across_restart()
{
    auto store = std::make_shared<MemoryStateStore>();
    uint64_t id = 0;
    {
        auto adapter = std::make_shared<ManualAdapter>();
        GatewayCore gateway(adapter, store);
        gateway.start();
        id = gateway.place(request("cancel-retry"));
        adapter->emit({ReportType::kAck, id, 1, 100000, 100, 0, {}});
        adapter->emit({ReportType::kFill, id, 2, 100000, 40, 0, {}});
        assert(gateway.cancel(id));
        adapter->emit({ReportType::kCancelRejected, id, 3, 0, 0, 20002, {}});
        assert(gateway.find(id)->status == OrderStatus::kCancelRejected);
        assert(gateway.find(id)->leaves_qty == 60);
    }
    auto adapter = std::make_shared<ManualAdapter>();
    GatewayCore restored(adapter, store);
    restored.start();
    assert(restored.cancel(id));
    adapter->emit({ReportType::kFill, id, 4, 100000, 20, 0, {}});
    assert(restored.find(id)->status == OrderStatus::kPartFilled);
    assert(restored.find(id)->cum_qty == 60);
    assert(restored.find(id)->leaves_qty == 40);
    adapter->emit({ReportType::kCancelRejected, id, 5, 0, 0, 20002, {}});
    assert(restored.cancel(id));
    adapter->emit({ReportType::kCancelled, id, 6, 0, 0, 0, {}});
    assert(restored.find(id)->status == OrderStatus::kPartFilledCancel);
    assert(restored.find(id)->cum_qty == 60);
}

}  // namespace

int main()
{
    test_redis_recovery();
    test_corrupt_redis_state_is_read_only();
    test_redis_scan_failure_is_not_empty_state();
    test_memory_store_restart_preserves_order_and_sequence();
    test_unknown_report_commit_failure_does_not_persist_dedup_marker();
    test_cancel_rejection_keeps_order_live_across_restart();

    auto adapter = std::make_shared<MockAdapter>();
    auto state = std::make_shared<MemoryStateStore>();
    auto risk = std::make_shared<BasicRiskChecker>();
    GatewayCore gateway(adapter, state, risk);
    gateway.start();

    adapter->set_place_mode(MockAdapter::PlaceMode::kPartialFill);
    const auto id = gateway.place(request("a"));
    assert(gateway.find(id)->status == OrderStatus::kPartFilled);
    assert(gateway.find(id)->cum_qty == 50);
    assert(gateway.cancel(id));
    assert(gateway.find(id)->status == OrderStatus::kPartFilledCancel);

    assert(gateway.place(request("a")) == id);
    adapter->emit_duplicate_last_report();
    assert(gateway.find(id)->cum_qty == 50);

    adapter->set_place_mode(MockAdapter::PlaceMode::kFill);
    const auto filled = gateway.place(request("b"));
    assert(gateway.find(filled)->status == OrderStatus::kFilled);

    auto bad = request("bad");
    bad.quantity = 0;
    const auto rejected = gateway.place(bad);
    assert(gateway.find(rejected)->status == OrderStatus::kRejected);

    risk->set_kill_switch(true);
    const auto killed = gateway.place(request("killed"));
    assert(gateway.find(killed)->status == OrderStatus::kRejected);

    risk->set_kill_switch(false);
    adapter->set_cancel_rejected(true);
    adapter->set_place_mode(MockAdapter::PlaceMode::kAck);
    const auto cancel_rejected = gateway.place(request("cancel-rejected"));
    assert(gateway.cancel(cancel_rejected));
    assert(gateway.find(cancel_rejected)->status == OrderStatus::kCancelRejected);
    gateway.stop();
}
