#include "t0_strategy/runtime/runtime.hpp"
#include "t0_strategy/runtime/process.hpp"

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {
using lumin::redis::RedisCache;
using lumin::t0::Journal;
using lumin::t0::RedisJournal;
using Record = std::tuple<uint64_t, std::string, int64_t>;

constexpr char kPrefix[] = "journal-test:";
constexpr char kKey[] = "t0/wal";
const std::string kFullKey = std::string(kPrefix) + kKey;
constexpr char kHistory[] = "7\t10\tv1|T\n";

class MemoryRedis final : public lumin::redis::Client {
public:
    bool get(std::string_view key, std::string& value) override {
        ++get_calls;
        if (get_fails) return false;
        const auto found = values.find(std::string(key));
        if (found == values.end()) return false;
        value = found->second;
        return true;
    }
    bool set(std::string_view key, std::string_view value) override {
        ++set_calls;
        if (set_fails) return false;
        values[std::string(key)] = std::string(value);
        return true;
    }
    bool del(std::string_view key) override { return values.erase(std::string(key)) != 0; }
    bool exists(std::string_view key) override { return values.contains(std::string(key)); }
    bool incr(std::string_view, int64_t, int64_t&) override { return false; }
    bool expire(std::string_view, int64_t) override { return false; }
    int64_t ttl(std::string_view) override { return -1; }
    std::vector<std::pair<std::string, std::string>> scan(std::string_view prefix) override {
        std::vector<std::pair<std::string, std::string>> result;
        for (const auto& entry : values) {
            if (entry.first.starts_with(prefix)) result.push_back(entry);
        }
        return result;
    }
    bool scan_checked(std::string_view prefix,
                      std::vector<std::pair<std::string, std::string>>& result) override {
        if (scan_fails && !partial_scan) {
            result.clear();
            return false;
        }
        result = scan(prefix);
        if (scan_fails) {
            if (result.size() > 1) result.resize(1);
            return false;
        }
        return true;
    }
    bool hget(std::string_view, std::string_view, std::string&) override { return false; }
    bool hset(std::string_view, std::string_view, std::string_view) override { return false; }
    bool hdel(std::string_view, std::string_view) override { return false; }
    bool hexists(std::string_view, std::string_view) override { return false; }
    bool hgetall(std::string_view, std::vector<std::pair<std::string, std::string>>&) override {
        return false;
    }
    bool hincrby(std::string_view, std::string_view, int64_t, int64_t&) override { return false; }

    std::map<std::string, std::string> values;
    size_t get_calls{0};
    size_t set_calls{0};
    bool get_fails{false};
    bool set_fails{false};
    bool scan_fails{false};
    bool partial_scan{false};
};

template <typename Store>
bool collect(const Store& journal, std::vector<Record>& records) {
    records.clear();
    return journal.replay([&](uint64_t id, const std::string& encoded, int64_t timestamp) {
        lumin::t0::Event event;
        assert(lumin::t0::decode_event(encoded, event));
        records.emplace_back(id, encoded, timestamp);
    });
}

void test_failed_scan_preserves_history(bool partial) {
    MemoryRedis redis;
    redis.values[kFullKey] = kHistory;
    redis.values[std::string(kPrefix) + "unrelated"] = "untouched";
    redis.scan_fails = true;
    redis.partial_scan = partial;
    const auto original = redis.values;
    RedisCache cache(redis, kPrefix);
    assert(!cache.durable_load_ok());
    if (partial) assert(!cache.local_snapshot().empty());
    RedisJournal journal(cache, kKey);
    std::vector<Record> records;
    assert(!collect(journal, records));
    assert(records.empty());
    assert(!journal.append(8, "v1|T", 20));
    lumin::t0::T0Process process;
    std::string error;
    assert(!process.configure_redis(&journal, true, &error));
    assert(process.persistence_failed() && process.stopping());
    assert(!error.empty());
    lumin::t0::T0Process no_recovery;
    assert(!no_recovery.configure_redis(&journal, false));
    assert(redis.values == original);
    assert(redis.set_calls == 0);
    assert(redis.get_calls == 0);
}

void test_complete_scan_avoids_get_and_survives_restart() {
    MemoryRedis redis;
    redis.values[kFullKey] = kHistory;
    redis.get_fails = true;
    const std::vector<Record> expected{{7, "v1|T", 10}, {8, "v1|T", 20}};
    {
        RedisCache cache(redis, kPrefix);
        RedisJournal journal(cache, kKey);
        std::vector<Record> records;
        assert(collect(journal, records));
        assert(records.size() == 1 && records.front() == expected.front());
        assert(journal.append(8, "v1|T", 20));
        assert(collect(journal, records));
        assert(records == expected);
        assert(redis.values.at(kFullKey) == std::string(kHistory) + "8\t20\tv1|T\n");
        assert(redis.get_calls == 0);
    }
    RedisCache cache(redis, kPrefix);
    RedisJournal journal(cache, kKey);
    std::vector<Record> records;
    assert(collect(journal, records));
    assert(records == expected);
    assert(redis.get_calls == 0);
}

void test_empty_scan_allows_first_create() {
    MemoryRedis redis;
    redis.get_fails = true;
    RedisCache cache(redis, kPrefix);
    RedisJournal journal(cache, kKey);
    std::vector<Record> records;
    assert(collect(journal, records));
    assert(records.empty());
    assert(journal.append(7, "v1|T", 10));
    assert(redis.values.at(kFullKey) == kHistory);
    assert(collect(journal, records));
    const std::vector<Record> expected{{7, "v1|T", 10}};
    assert(records == expected);
    assert(redis.get_calls == 0);
}

void test_failed_set_keeps_snapshot_unchanged() {
    MemoryRedis redis;
    redis.values[kFullKey] = kHistory;
    redis.set_fails = true;
    RedisCache cache(redis, kPrefix);
    RedisJournal journal(cache, kKey);
    const auto original_snapshot = cache.local_snapshot();
    assert(!journal.append(8, "v1|T", 20));
    assert(redis.set_calls == 1);
    assert(redis.values.at(kFullKey) == kHistory);
    assert(cache.local_snapshot() == original_snapshot);
    std::vector<Record> records;
    assert(collect(journal, records));
    const std::vector<Record> expected{{7, "v1|T", 10}};
    assert(records == expected);
}

void test_unterminated_redis_history_fails_closed() {
    for (const auto& tail : {std::string("torn"), std::string("8\t20\tv1|T")}) {
        MemoryRedis redis;
        redis.values[kFullKey] = std::string(kHistory) + tail;
        const auto original = redis.values;
        RedisCache cache(redis, kPrefix);
        RedisJournal journal(cache, kKey);
        std::vector<Record> records;
        assert(!collect(journal, records));
        assert(records.empty());
        assert(!journal.append(9, "v1|T", 30));
        assert(redis.values == original);
        assert(redis.set_calls == 0);
    }
}

class CaptureTransport final : public lumin::t0::IProcessTransport {
public:
    bool poll(lumin::t0::Event&) override { return false; }
    bool publish(const lumin::wire::ChildOrderMsg& order) override {
        orders.push_back(order);
        return true;
    }
    std::vector<lumin::wire::ChildOrderMsg> orders;
};

void test_redis_restart_restores_frozen_child_outbox() {
    constexpr uint64_t instance_id = 0x8001000100000001ULL;
    constexpr uint64_t start_request_id = 102;
    lumin::wire::ChildOrderMsg frozen{};
    frozen.parent_id = instance_id;
    frozen.client_order_id = (instance_id & 0xFFFFFFFF00000000ULL) | 17;
    frozen.acct_id = 1;
    frozen.prod_id = 2;
    std::strncpy(frozen.symbol, "000001", sizeof(frozen.symbol) - 1);
    frozen.biz = static_cast<uint8_t>(lumin::wire::Biz::kSpot);
    frozen.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    frozen.type = static_cast<uint8_t>(lumin::wire::OrdType::kLimit);
    frozen.source = static_cast<uint8_t>(lumin::t0::IntentSource::Grid);
    frozen.price = 99'000;
    frozen.qty = 100;
    frozen.signal_id[0] = 42;
    frozen.signal_ts_ns = 5;

    MemoryRedis redis;
    redis.get_fails = true;
    {
        RedisCache cache(redis, kPrefix);
        RedisJournal journal(cache, kKey);
        auto append = [&](const lumin::t0::Event& event) {
            std::string encoded;
            assert(lumin::t0::encode_event(event, encoded));
            assert(journal.append(event.t0_instance_id, encoded, event.now_ns));
        };
        lumin::t0::Event create;
        create.type = lumin::t0::EventType::EntityControl;
        create.t0_instance_id = instance_id;
        create.now_ns = 1;
        create.control.entity_id = instance_id;
        create.control.ctrl_id = 101;
        create.control.entity = 2;
        create.control.action = 1;
        create.control.acct_id = frozen.acct_id;
        create.control.prod_id = frozen.prod_id;
        create.control.price_lo = 100'000;
        create.control.total_qty = 300;
        std::memcpy(create.control.symbol, frozen.symbol, sizeof(frozen.symbol));
        create.control.params[0] = {2008, 1, 0, 20'000};
        append(create);
        auto start = create;
        start.now_ns = 2;
        start.control.ctrl_id = start_request_id;
        start.control.action = 2;
        append(start);
        lumin::t0::Event reservation;
        reservation.type = lumin::t0::EventType::ReservationEvent;
        reservation.t0_instance_id = instance_id;
        reservation.now_ns = 3;
        reservation.reservation.parent_id = instance_id;
        reservation.reservation.request_id = start_request_id;
        append(reservation);
        lumin::t0::Event availability;
        availability.type = lumin::t0::EventType::Availability;
        availability.t0_instance_id = instance_id;
        availability.now_ns = 4;
        availability.availability = {instance_id, 10'000, 1, 4, 20'000};
        append(availability);
        lumin::t0::Event decision;
        decision.type = lumin::t0::EventType::ChildDecision;
        decision.t0_instance_id = instance_id;
        decision.now_ns = 5;
        decision.order = frozen;
        decision.grid_index = 0;
        append(decision);
    }
    const auto committed_history = redis.values.at(kFullKey);
    RedisCache restarted_cache(redis, kPrefix);
    RedisJournal restarted_journal(restarted_cache, kKey);
    auto transport = std::make_unique<CaptureTransport>();
    auto* capture = transport.get();
    lumin::t0::T0Process restarted(std::move(transport));
    std::string error;
    assert(restarted.configure_redis(&restarted_journal, true, &error));
    assert(error.empty());
    assert(!restarted.persistence_failed());
    assert(restarted.pending_orders() == 1);
    const auto* instance = restarted.runtime().find(instance_id);
    assert(instance != nullptr);
    assert(instance->lifecycle() == lumin::t0::LifecycleState::Running);
    assert(instance->pending_qty() == frozen.qty);
    assert(instance->child_grid_index(frozen.client_order_id) == 0);
    assert(restarted.run_once(6) == 0);
    assert(capture->orders.size() == 1);
    assert(std::memcmp(&capture->orders.front(), &frozen, sizeof(frozen)) == 0);
    assert(restarted.published_orders() == 1);
    assert(restarted.pending_orders() == 0);
    assert(instance->pending_qty() == frozen.qty);
    assert(redis.values.at(kFullKey) == committed_history);
    assert(redis.get_calls == 0);
}

class TemporaryDirectory final {
public:
    TemporaryDirectory() {
        char name[] = "/tmp/lumin-t0-journal-XXXXXX";
        const char* result = ::mkdtemp(name);
        assert(result != nullptr);
        path = result;
    }
    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    std::filesystem::path path;
};

void write_file(const std::filesystem::path& path, const std::string& contents) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << contents;
    file.close();
    assert(file);
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

void test_local_missing_file_is_empty_but_directory_is_error() {
    TemporaryDirectory temporary;
    Journal missing((temporary.path / "missing.wal").string());
    std::vector<Record> records;
    assert(collect(missing, records));
    assert(records.empty());
    assert(!std::filesystem::exists(missing.path()));
    Journal directory(temporary.path.string());
    assert(!collect(directory, records));
    assert(records.empty());
}

void test_corrupt_middle_record_is_rejected_and_preserved() {
    TemporaryDirectory temporary;
    const auto path = temporary.path / "corrupt.wal";
    const std::string contents = std::string(kHistory) + "malformed-record\n8\t20\tv1|T\n";
    write_file(path, contents);
    Journal journal(path.string());
    std::vector<Record> records;
    assert(!collect(journal, records));
    assert(records.size() == 1);
    assert(read_file(path) == contents);
}

void test_torn_tail_is_repaired_before_append() {
    for (const auto& tail : {std::string("torn"), std::string("8\t20\tv1|T")}) {
        TemporaryDirectory temporary;
        const auto path = temporary.path / "tail.wal";
        write_file(path, std::string(kHistory) + tail);
        Journal journal(path.string());
        std::vector<Record> records;
        assert(collect(journal, records));
        const std::vector<Record> initial{{7, "v1|T", 10}};
        assert(records == initial);
        assert(read_file(path) == kHistory);
        assert(journal.append(9, "v1|T", 30));
        Journal restarted(path.string());
        assert(collect(restarted, records));
        const std::vector<Record> expected{{7, "v1|T", 10}, {9, "v1|T", 30}};
        assert(records == expected);
        assert(read_file(path) == std::string(kHistory) + "9\t30\tv1|T\n");
    }
}
}  // namespace

int main() {
    test_failed_scan_preserves_history(false);
    test_failed_scan_preserves_history(true);
    test_complete_scan_avoids_get_and_survives_restart();
    test_empty_scan_allows_first_create();
    test_failed_set_keeps_snapshot_unchanged();
    test_unterminated_redis_history_fails_closed();
    test_redis_restart_restores_frozen_child_outbox();
    test_local_missing_file_is_empty_but_directory_is_error();
    test_corrupt_middle_record_is_rejected_and_preserved();
    test_torn_tail_is_repaired_before_append();
}
