#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_set>

#include "comm/wire/md_msgs.h"

namespace lumin::market_data {

struct BarConfig {
    std::string journal_file;
    bool legacy_local_timestamps{false};
    // 回放用源时间；真实实时适配器可启用系统时钟和收盘宽限。
    bool wall_clock{false};
    int64_t close_delay_ms{2000};
    std::unordered_set<std::string> holidays;
};

// 单生产者/单消费者：init/finish 在慢路径；submit 可在行情热路径调用，
// 不分配、不加锁、不操作文件。队列满或磁盘失败返回 false，调用方必须显式报错。
// JSONL 日志由后台单写者持有 flock，Python 按完整行和 byte offset 消费。
class BarPipeline {
  public:
    BarPipeline();
    ~BarPipeline();
    BarPipeline(const BarPipeline&) = delete;
    BarPipeline& operator=(const BarPipeline&) = delete;
    int init(const BarConfig& config, std::string* error);
    bool submit(const wire::MdL1Snapshot& snapshot);
    bool finish();
    uint64_t queued() const
    {
        return write_pos_.load(std::memory_order_acquire) - read_pos_.load(std::memory_order_acquire);
    }
    bool failed() const { return failed_.load(std::memory_order_acquire); }

  private:
    static constexpr size_t kCapacity = 65'536;
    void run();
    bool write_record(const std::string& record);
    BarConfig config_;
    std::unique_ptr<wire::MdL1Snapshot[]> queue_;
    alignas(64) std::atomic<uint64_t> write_pos_{0};
    alignas(64) std::atomic<uint64_t> read_pos_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> failed_{false};
    std::thread worker_;
    int fd_{-1};
    uint64_t boot_id_{0};
};
}  // namespace lumin::market_data
