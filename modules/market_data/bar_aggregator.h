#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "comm/wire/md_msgs.h"

namespace lumin::market_data {

struct MinuteBar {
    std::string symbol;
    std::string trading_day;
    int64_t bucket_start_ns{0};
    int64_t bucket_end_ns{0};
    int64_t open_e4{0};
    int64_t high_e4{0};
    int64_t low_e4{0};
    int64_t close_e4{0};
    int64_t volume{0};
    int64_t amount_e4{0};
    uint64_t source_seq_first{0};
    uint64_t source_seq_last{0};
    uint64_t version{1};
    int64_t updated_ts_ns{0};
    bool is_final{false};
    std::string status{"normal"};
};

// 单线程使用。只在 BarPipeline 的后台线程聚合，不在行情分发线程做分配或文件操作。
// 输入必须为上海交易时段的 epoch ns；休市、重复和乱序输入不会回退当前 Bar。
class MinuteBarAggregator {
  public:
    explicit MinuteBarAggregator(std::unordered_set<std::string> holidays = {});
    std::vector<MinuteBar> on_snapshot(const wire::MdL1Snapshot& snapshot);
    std::vector<MinuteBar> advance(int64_t event_time_ns);
    std::vector<MinuteBar> finish();
    uint64_t rejected_count() const { return rejected_count_; }
    int64_t last_event_time() const { return last_event_time_ns_; }

  private:
    struct State {
        std::optional<MinuteBar> current;
        std::string day;
        int64_t last_ts_ns{0};
        int64_t closed_end_ns{0};
        uint64_t last_seq{0};
        int64_t total_volume{0};
        int64_t total_amount{0};
        bool has_baseline{false};
    };
    std::unordered_map<std::string, State> states_;
    std::unordered_set<std::string> holidays_;
    uint64_t rejected_count_{0};
    int64_t last_event_time_ns_{0};
};

}  // namespace lumin::market_data
