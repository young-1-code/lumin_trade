#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lumin/redis/cache.hpp"
#include "strategy_engine/domain/types.hpp"

namespace lumin::strategy {

// A durable executor image.  The wire ParentState/Progress messages are
// projections only; recovery needs the configuration, pending child orders
// and report de-duplication set as well.
struct StrategySnapshot {
    static constexpr uint32_t kLegacyVersion = 1;
    static constexpr uint32_t kVersion = 2;

    uint32_t version{kVersion};
    Config config{};
    ParentStatus status{ParentStatus::Pending};
    MarketData market{};
    bool has_market{false};
    bool start_requested{false};
    bool reservation_pending{false};
    bool reservation_held{false};
    uint64_t reservation_request_id{0};
    uint64_t reserve_request_id{0};
    uint64_t release_request_id{0};
    int64_t filled_qty{0};
    int64_t avg_fill_price_e4{0};
    int64_t next_slice_ns{0};
    uint64_t next_client_order_seq{1};
    // Last generated Snowflake child ID. It is retained in the snapshot so a
    // restart can advance a same-worker generator before emitting new orders.
    uint64_t next_client_order_id{1};
    // POV keeps a small amount of strategy-specific state outside the common
    // executor fields. Persist it so a restart does not count the same market
    // volume interval twice.
    int64_t pov_last_volume{0};
    bool pov_has_volume{false};

    // Outputs are committed together with the executor image before they are
    // published to byte_channel. A restart can therefore replay an output
    // that crossed the process boundary while its acknowledgement was lost.
    // payload stores the exact fixed-size wire body for the output kind.
    struct PendingOutput {
        uint8_t kind{0};
        std::string payload;
    };
    std::vector<PendingOutput> outbox;

    struct PendingChild {
        uint64_t client_order_id{0};
        int64_t quantity{0};
    };
    std::vector<PendingChild> pending;
    std::vector<uint64_t> processed_reports;
};

class IStrategyStateStore {
 public:
    virtual ~IStrategyStateStore() = default;
    // Missing state is a valid empty result. Corrupt state returns false.
    virtual bool load(uint64_t parent_id, StrategySnapshot& snapshot) = 0;
    // Enumerate all durable snapshots for process restart. The default keeps
    // compatibility with stores that only support keyed load/commit; such a
    // store simply starts without automatic reconstruction.
    virtual bool load_all(std::vector<StrategySnapshot>& snapshots)
    {
        snapshots.clear();
        return true;
    }
    // The caller must only advance its in-memory state after commit succeeds.
    virtual bool commit(const StrategySnapshot& snapshot) = 0;
};

class MemoryStrategyStateStore final : public IStrategyStateStore {
 public:
    bool load(uint64_t parent_id, StrategySnapshot& snapshot) override;
    bool load_all(std::vector<StrategySnapshot>& snapshots) override;
    bool commit(const StrategySnapshot& snapshot) override;

 private:
    std::vector<std::pair<uint64_t, StrategySnapshot>> snapshots_;
};

// Redis-backed state store. Each parent has one versioned string key, so a
// snapshot is observed atomically at the Redis SET boundary.
class RedisStrategyStateStore final : public IStrategyStateStore {
 public:
    explicit RedisStrategyStateStore(lumin::redis::RedisCache& cache,
                                     std::string key_prefix = "strategy:snapshot:")
        : cache_(cache), key_prefix_(std::move(key_prefix))
    {}

    bool load(uint64_t parent_id, StrategySnapshot& snapshot) override;
    bool load_all(std::vector<StrategySnapshot>& snapshots) override;
    bool commit(const StrategySnapshot& snapshot) override;

 private:
    std::string key(uint64_t parent_id) const;
    lumin::redis::RedisCache& cache_;
    std::string key_prefix_;
};

// Exposed for deterministic unit tests and for future migration tooling.
std::string encode_strategy_snapshot(const StrategySnapshot& snapshot);
bool decode_strategy_snapshot(std::string_view encoded, StrategySnapshot& snapshot);

}  // namespace lumin::strategy
