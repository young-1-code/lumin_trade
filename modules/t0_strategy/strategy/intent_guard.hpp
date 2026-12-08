#pragma once

#include <cstdint>

#include "t0_strategy/strategy/types.hpp"

namespace lumin::t0 {

struct GuardContext {
    int64_t deviation_qty{0};
    int64_t pending_buy_qty{0};
    int64_t pending_sell_qty{0};
    int64_t market_last_e4{0};
    int64_t max_deviation_qty{0};
    int64_t band_step_ppm{0};
    int64_t chase_limit_ppm{0};
    int64_t available_trade_qty{0};
    int64_t now_ns{0};
    int64_t signal_ts_ns{0};
    int64_t signal_stale_ns{0};
    uint32_t signal_confidence_ppm{0};
    uint32_t min_confidence_ppm{0};
    bool has_signal{false};
};

class IntentGuard final {
public:
    static bool check(const Intent& intent, const GuardContext& context);
};

}  // namespace lumin::t0
