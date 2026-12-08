#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace lumin::t0 {

enum class LifecycleState : uint8_t { Loaded, Running, Paused, Stopped };
enum class RuntimeMode : uint8_t { Normal, Dormant, CloseOnly, DayEnd, Resyncing, Safe };
enum class IntentSource : uint8_t { Grid = 1, Flat = 2, Protect = 3 };
enum class LevelState : uint8_t { Dormant, Armed, Ordered, Filled, WaitingRecovery };

struct Signal {
    std::array<uint8_t, 16> signal_id{};
    std::string symbol;
    int64_t ts_ns{0};
    int32_t direction{0};
    uint32_t confidence_ppm{0};
    float score{0.0F};
    std::string model_version;
};

struct Market {
    std::string symbol;
    uint64_t md_seq{0};
    int64_t ts_ns{0};
    int64_t recv_ts_ns{0};
    int64_t last_e4{0};
};

struct Availability {
    uint64_t t0_instance_id{0};
    int64_t available_trade_qty{0};
    uint64_t snapshot_seq{0};
    int64_t effective_ts_ns{0};
    int64_t trading_day{0};
};

struct Config {
    uint64_t t0_instance_id{0};
    uint32_t acct_id{0};
    uint32_t prod_id{0};
    std::string symbol;
    int64_t base_qty{0};
    int64_t anchor_e4{0};
    int64_t band_step_ppm{10'000};
    int64_t qty_per_level{0};
    int64_t max_deviation_qty{0};
    uint32_t band_levels{3};
    uint32_t confidence_lo_ppm{600'000};
    uint32_t confidence_hi_ppm{750'000};
    int64_t signal_stale_ns{180'000'000'000LL};
    int64_t panic_move_ppm{20'000};
    int64_t chase_limit_ppm{5'000};
    int64_t trading_day{0};
    uint64_t config_version{0};
};

struct Intent {
    uint64_t t0_instance_id{0};
    uint64_t client_order_id{0};
    std::string symbol;
    uint8_t side{0};
    int64_t price_e4{0};
    int64_t quantity{0};
    IntentSource source{IntentSource::Grid};
    std::array<uint8_t, 16> signal_id{};
    int64_t signal_ts_ns{0};
    uint32_t confidence_ppm{0};
    int32_t level{-1};
};

struct ReservationState {
    bool confirmed{false};
    bool failed{false};
    uint64_t request_id{0};
};

}  // namespace lumin::t0
