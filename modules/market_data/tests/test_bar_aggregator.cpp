#include <cassert>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <unistd.h>

#include "market_data/bar/bar_pipeline.h"

#include "market_data/bar/bar_aggregator.h"

namespace {
constexpr int64_t kOpen = 1'795'656'600'000'000'000LL;  // 2026-11-26 09:30 +08
constexpr int64_t kSecond = 1'000'000'000LL;
lumin::wire::MdL1Snapshot quote(int64_t ts, uint64_t seq, int64_t price, int64_t volume)
{
    lumin::wire::MdL1Snapshot value{};
    std::strcpy(value.symbol, "600519");
    value.ts_ns = ts;
    value.md_seq = seq;
    value.last = price;
    value.total_volume = volume;
    value.total_amount = volume * price;
    return value;
}
}  // namespace

int main()
{
    lumin::market_data::MinuteBarAggregator aggregator;
    auto updates = aggregator.on_snapshot(quote(kOpen + kSecond, 1, 100000, 100));
    assert(updates.size() == 1 && updates[0].volume == 100);
    updates = aggregator.on_snapshot(quote(kOpen + 30 * kSecond, 2, 110000, 160));
    assert(updates[0].open_e4 == 100000 && updates[0].high_e4 == 110000 && updates[0].volume == 160);
    assert(aggregator.on_snapshot(quote(kOpen + 31 * kSecond, 2, 999999, 999)).empty());
    updates = aggregator.on_snapshot(quote(kOpen + 61 * kSecond, 3, 90000, 200));
    assert(updates.size() == 2 && updates[0].is_final && updates[1].volume == 40);
    assert(aggregator.on_snapshot(quote(kOpen + 40 * kSecond, 4, 999999, 999)).empty());
    updates = aggregator.advance(kOpen + 124 * kSecond);
    assert(updates.size() == 1 && updates[0].is_final);
    assert(aggregator.finish().empty());
    assert(aggregator.on_snapshot(quote(kOpen + 181 * kSecond, 4, 90000, 200)).empty());
    assert(aggregator.advance(kOpen + 250 * kSecond).empty()); // 无成交不补空 Bar。
    assert(aggregator.on_snapshot(quote(std::numeric_limits<int64_t>::max(), 5, 90000, 200)).empty());

    lumin::market_data::MinuteBarAggregator close;
    updates = close.on_snapshot(quote(kOpen + 120 * 60 * kSecond, 1, 100000, 100));
    assert(updates.size() == 1 && updates[0].bucket_end_ns == kOpen + 120 * 60 * kSecond);
    assert(updates[0].status == "partial" && updates[0].volume == 0);
    lumin::market_data::MinuteBarAggregator full_session;
    full_session.on_snapshot(quote(kOpen + kSecond, 1, 100000, 100));
    full_session.on_snapshot(quote(kOpen + 120 * 60 * kSecond, 2, 100000, 120));
    assert(full_session.finish().back().status == "normal");
    assert(close.on_snapshot(quote(kOpen + 150 * 60 * kSecond, 2, 100000, 100)).empty());

    // A global market stream may interleave symbols. One symbol's newer
    // timestamp must not make another symbol's valid snapshot a late event.
    lumin::market_data::MinuteBarAggregator interleaved;
    auto first_a = quote(kOpen + kSecond, 1, 100000, 100);
    auto first_b = quote(kOpen + kSecond, 1, 100000, 100);
    std::strcpy(first_b.symbol, "000001");
    auto newer_a = quote(kOpen + 61 * kSecond, 2, 100000, 120);
    auto older_b = quote(kOpen + 30 * kSecond, 2, 110000, 130);
    std::strcpy(older_b.symbol, "000001");
    assert(interleaved.on_snapshot(first_a).size() == 1);
    assert(interleaved.on_snapshot(first_b).size() == 1);
    assert(interleaved.on_snapshot(newer_a).size() == 2);
    assert(interleaved.on_snapshot(older_b).size() == 1);

    lumin::market_data::MinuteBarAggregator holiday({"2026-11-26"});
    assert(holiday.on_snapshot(quote(kOpen, 1, 100000, 100)).empty());
    lumin::market_data::MinuteBarAggregator next_day;
    next_day.on_snapshot(quote(kOpen, 1, 100000, 100));
    updates = next_day.on_snapshot(quote(kOpen + 24 * 3600 * kSecond, 1, 100000, 50));
    assert(updates.back().volume == 50);  // 新交易日源序号重置。
    const std::string journal = "/tmp/lumin-bar-pipeline-" + std::to_string(::getpid()) + ".jsonl";
    std::remove(journal.c_str());
    lumin::market_data::BarConfig config;
    config.journal_file = journal;
    lumin::market_data::BarPipeline pipeline;
    std::string error;
    assert(pipeline.init(config, &error) == 0);
    lumin::market_data::BarPipeline concurrent;
    assert(concurrent.init(config, &error) != 0); // 单写者，拒绝争用同一日志。
    assert(pipeline.submit(quote(kOpen + kSecond, 1, 100000, 100)));
    assert(pipeline.submit(quote(kOpen + 62 * kSecond, 2, 110000, 160)));
    assert(pipeline.finish());
    assert(!pipeline.submit(quote(kOpen + 63 * kSecond, 3, 110000, 160)));
    std::ifstream input(journal);
    const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(text.find("\"event\":\"bar\"") != std::string::npos);
    // Offline replay is driven by source order and does not emit a wall-clock
    // watermark. The end record closes the remaining source buckets.
    assert(text.find("\"aborted\":false") != std::string::npos);
    assert(text.find("\"is_final\":true") != std::string::npos);
    input.close();
    { std::ofstream partial(journal, std::ios::app); partial << "{"; }
    lumin::market_data::BarPipeline damaged;
    assert(damaged.init(config, &error) != 0); // 不把崩溃留下的半行拼成合法记录。
    std::remove(journal.c_str());
    return 0;
}
