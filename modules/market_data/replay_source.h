#pragma once

#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include "comm/wire/md_msgs.h"

namespace lumin::market_data {

// AkShare 的日线结果被规范化为这一组列：symbol,ts_ns,open,high,low,last,
// pre_close,total_volume,total_amount。回放器只依赖标准库，因此生产进程
// 不需要在运行时安装 Python/AkShare。
struct SnapshotRecord {
    wire::MdL1Snapshot value{};
};

struct SignalRecord {
    wire::MdSignal value{};
};

class ReplaySource {
  public:
    int load_snapshots(const std::string& path, std::string* error);
    int load_signals(const std::string& path, std::string* error);

    const std::vector<SnapshotRecord>& snapshots() const { return snapshots_; }
    const std::vector<SignalRecord>& signals() const { return signals_; }

  private:
    std::vector<SnapshotRecord> snapshots_;
    std::vector<SignalRecord> signals_;
};

}  // namespace lumin::market_data
