#include "market_data/bar/bar_aggregator.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

namespace lumin::market_data {
namespace {
constexpr int64_t kSecond = 1'000'000'000LL;
constexpr int64_t kMinute = 60 * kSecond;
constexpr int64_t kDay = 86'400 * kSecond;
constexpr int64_t kOffset = 8 * 3600 * kSecond;
constexpr int64_t kOpen = (9 * 60 + 30) * kMinute;

struct TimeBucket {
    std::string day;
    int64_t start;
    bool is_opening_minute;
};

std::optional<TimeBucket> bucket(int64_t ts_ns, const std::unordered_set<std::string>& holidays)
{
    if (ts_ns <= 0 || ts_ns > std::numeric_limits<int64_t>::max() - kOffset - kDay) return std::nullopt;
    const int64_t local = ts_ns + kOffset;
    const int64_t day_start = (local / kDay) * kDay;
    const auto days = std::chrono::sys_days{std::chrono::days{local / kDay}};
    const std::chrono::weekday weekday{days};
    if (weekday == std::chrono::Saturday || weekday == std::chrono::Sunday) return std::nullopt;
    const std::chrono::year_month_day ymd{days};
    char text[16]{};
    std::snprintf(text, sizeof(text), "%04d-%02u-%02u", static_cast<int>(ymd.year()),
                  static_cast<unsigned>(ymd.month()), static_cast<unsigned>(ymd.day()));
    if (holidays.count(text) != 0) return std::nullopt;
    int64_t time = local - day_start;
    // 收市整点成交归入上一分钟，避免遗漏 11:30/15:00 的最后一笔。
    if (time == (11 * 60 + 30) * kMinute || time == 15 * 60 * kMinute) --time;
    if (!((time >= kOpen && time < (11 * 60 + 30) * kMinute) ||
          (time >= 13 * 60 * kMinute && time < 15 * 60 * kMinute))) {
        return std::nullopt;
    }
    const int64_t minute_start = (time / kMinute) * kMinute;
    return TimeBucket{text, day_start - kOffset + minute_start, minute_start == kOpen};
}

MinuteBar close_bar(MinuteBar bar)
{
    bar.is_final = true;
    ++bar.version;
    return bar;
}
}  // namespace

MinuteBarAggregator::MinuteBarAggregator(std::unordered_set<std::string> holidays)
    : holidays_(std::move(holidays))
{
}

std::vector<MinuteBar> MinuteBarAggregator::on_snapshot(const wire::MdL1Snapshot& snapshot)
{
    std::vector<MinuteBar> result;
    const auto time = bucket(snapshot.ts_ns, holidays_);
    const size_t size = strnlen(snapshot.symbol, sizeof(snapshot.symbol));
    if (!time || size == 0 || size == sizeof(snapshot.symbol) || snapshot.last <= 0 ||
        snapshot.total_volume < 0 || snapshot.total_amount < 0) {
        ++rejected_count_;
        return result;
    }
    const std::string symbol(snapshot.symbol, size);
    if (!std::all_of(symbol.begin(), symbol.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        })) {
        ++rejected_count_;
        return result;
    }
    State& state = states_[symbol];
    const bool same_day = state.day == time->day;
    if (snapshot.ts_ns < state.last_ts_ns || time->start < state.closed_end_ns ||
        (same_day && snapshot.md_seq != 0 && snapshot.md_seq <= state.last_seq)) {
        ++rejected_count_;
        return result;
    }
    last_event_time_ns_ = std::max(last_event_time_ns_, snapshot.ts_ns);
    if (state.current && state.current->bucket_start_ns != time->start) {
        result.push_back(close_bar(*state.current));
        state.closed_end_ns = state.current->bucket_end_ns;
        state.current.reset();
    }
    const bool reset = !same_day || !state.has_baseline;
    const bool rollback = !reset && (snapshot.total_volume < state.total_volume ||
                                    snapshot.total_amount < state.total_amount);
    // 盘中首次接入只建立基线，不把盘初至今累计量放进一个分钟桶。
    const int64_t volume = reset ? (time->is_opening_minute ? snapshot.total_volume : 0)
                                 : (rollback ? 0 : snapshot.total_volume - state.total_volume);
    const int64_t amount = reset ? (time->is_opening_minute ? snapshot.total_amount : 0)
                                 : (rollback ? 0 : snapshot.total_amount - state.total_amount);
    if (!reset && !rollback && volume == 0 && amount == 0) {
        state.last_seq = snapshot.md_seq;
        state.last_ts_ns = snapshot.ts_ns;
        return result;  // 静态盘口快照不伪造零成交分钟。
    }
    const int64_t old_volume = state.current ? state.current->volume : 0;
    const int64_t old_amount = state.current ? state.current->amount_e4 : 0;
    if (volume > std::numeric_limits<int64_t>::max() - old_volume ||
        amount > std::numeric_limits<int64_t>::max() - old_amount) {
        ++rejected_count_;
        return result;
    }
    if (!state.current) {
        MinuteBar bar;
        bar.symbol = symbol;
        bar.trading_day = time->day;
        bar.bucket_start_ns = time->start;
        bar.bucket_end_ns = time->start + kMinute;
        bar.open_e4 = bar.high_e4 = bar.low_e4 = bar.close_e4 = snapshot.last;
        bar.source_seq_first = snapshot.md_seq;
        if (reset && !time->is_opening_minute) bar.status = "partial";
        state.current = std::move(bar);
    } else {
        ++state.current->version;
    }
    MinuteBar& bar = *state.current;
    bar.high_e4 = std::max(bar.high_e4, snapshot.last);
    bar.low_e4 = std::min(bar.low_e4, snapshot.last);
    bar.close_e4 = snapshot.last;
    bar.volume += volume;
    bar.amount_e4 += amount;
    bar.source_seq_last = snapshot.md_seq;
    bar.updated_ts_ns = snapshot.ts_ns;
    if (rollback) bar.status = "source_degraded";
    state.day = time->day;
    state.last_seq = snapshot.md_seq;
    state.last_ts_ns = snapshot.ts_ns;
    state.total_volume = snapshot.total_volume;
    state.total_amount = snapshot.total_amount;
    state.has_baseline = true;
    result.push_back(bar);
    return result;
}

std::vector<MinuteBar> MinuteBarAggregator::advance(int64_t event_time_ns)
{
    std::vector<MinuteBar> result;
    for (auto& [symbol, state] : states_) {
        (void)symbol;
        if (state.current && state.current->bucket_end_ns <= event_time_ns) {
            result.push_back(close_bar(*state.current));
            state.closed_end_ns = state.current->bucket_end_ns;
            state.current.reset();
        }
    }
    return result;
}

std::vector<MinuteBar> MinuteBarAggregator::finish()
{
    std::vector<MinuteBar> result;
    for (auto& [symbol, state] : states_) {
        (void)symbol;
        if (state.current) {
            if (state.current->updated_ts_ns < state.current->bucket_end_ns) state.current->status = "partial";
            result.push_back(close_bar(*state.current));
            state.closed_end_ns = state.current->bucket_end_ns;
            state.current.reset();
        }
    }
    return result;
}
}  // namespace lumin::market_data
