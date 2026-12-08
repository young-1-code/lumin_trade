#include "market_data/bar/bar_pipeline.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <limits>
#include <sstream>
#include <utility>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "market_data/bar/bar_aggregator.h"

namespace lumin::market_data {
namespace {
std::string encode_bar(const MinuteBar& bar)
{
    std::ostringstream out;
    out << "\"bar\":{\"symbol\":\"" << bar.symbol << "\",\"interval\":\"1m\",\"trading_day\":\""
        << bar.trading_day << "\",\"bucket_start_ns\":" << bar.bucket_start_ns
        << ",\"bucket_end_ns\":" << bar.bucket_end_ns << ",\"open_e4\":\"" << bar.open_e4
        << "\",\"high_e4\":\"" << bar.high_e4 << "\",\"low_e4\":\"" << bar.low_e4
        << "\",\"close_e4\":\"" << bar.close_e4 << "\",\"volume\":\"" << bar.volume
        << "\",\"amount_e4\":\"" << bar.amount_e4 << "\",\"source_seq_first\":" << bar.source_seq_first
        << ",\"source_seq_last\":" << bar.source_seq_last << ",\"version\":" << bar.version
        << ",\"updated_ts_ns\":" << bar.updated_ts_ns << ",\"is_final\":" << (bar.is_final ? "true" : "false")
        << ",\"status\":\"" << bar.status << "\",\"quality\":\"l1_snapshot\"}";
    return out.str();
}
}  // namespace

BarPipeline::BarPipeline() = default;
BarPipeline::~BarPipeline() { finish(); }

int BarPipeline::init(const BarConfig& config, std::string* error)
{
    if (config.journal_file.empty() || config.close_delay_ms < 0 || config.close_delay_ms > 60'000 || fd_ != -1 || stopping_.load()) return 1;
    config_ = config;
    std::error_code filesystem_error;
    const auto parent = std::filesystem::path(config.journal_file).parent_path();
    if (!parent.empty()) std::filesystem::create_directories(parent, filesystem_error);
    if (filesystem_error) {
        if (error != nullptr) *error = "cannot create bar journal directory";
        return 1;
    }
    fd_ = ::open(config.journal_file.c_str(), O_CREAT | O_RDWR | O_APPEND, 0600);
    if (fd_ < 0 || ::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
        if (error != nullptr) *error = "cannot open/lock bar journal";
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
        return 1;
    }
    // 崩溃留下半行时拒绝追加；离线修复后才能继续，不把半行当成完整 Bar。
    const off_t end = ::lseek(fd_, 0, SEEK_END);
    char last = '\n';
    if (end < 0 || (end > 0 && (::pread(fd_, &last, 1, end - 1) != 1 || last != '\n'))) {
        if (error != nullptr) *error = "bar journal has an incomplete tail; repair before restart";
        ::close(fd_);
        fd_ = -1;
        return 1;
    }
    queue_ = std::make_unique<wire::MdL1Snapshot[]>(kCapacity);
    boot_id_ = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    worker_ = std::thread(&BarPipeline::run, this);
    return 0;
}

bool BarPipeline::submit(const wire::MdL1Snapshot& snapshot)
{
    if (!worker_.joinable() || failed() || stopping_.load(std::memory_order_acquire)) return false;
    const uint64_t pos = write_pos_.load(std::memory_order_relaxed);
    // acquire 与消费者 release 配对，禁止覆盖未消费的快照。
    if (pos - read_pos_.load(std::memory_order_acquire) >= kCapacity) {
        failed_.store(true, std::memory_order_release);
        return false;
    }
    queue_[pos % kCapacity] = snapshot;
    write_pos_.store(pos + 1, std::memory_order_release);
    return true;
}

bool BarPipeline::write_record(const std::string& record)
{
    size_t offset = 0;
    while (offset < record.size()) {
        const ssize_t written = ::write(fd_, record.data() + offset, record.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) {
            failed_.store(true, std::memory_order_release);
            return false;
        }
        offset += static_cast<size_t>(written);
    }
    return true;
}

void BarPipeline::run()
{
    MinuteBarAggregator aggregator(config_.holidays);
    uint64_t seq = 0;
    const auto prefix = [&]() {
        return "{\"schema\":1,\"boot_id\":\"" + std::to_string(boot_id_) + "\",\"seq\":" +
               std::to_string(++seq) + ",";
    };
    if (!write_record(prefix() + "\"event\":\"begin\"}\n")) return;
    auto last_sync = std::chrono::steady_clock::now();
    int64_t source_time = 0;
    int64_t watermark = 0;
    auto last_watermark = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    const auto emit_watermark = [&]() {
        const int64_t clock_time = config_.wall_clock ? std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count() : source_time;
        const int64_t next = clock_time - config_.close_delay_ms * 1'000'000LL;
        if (next <= watermark) return true;
        for (const auto& bar : aggregator.advance(next)) {
            if (!write_record(prefix() + "\"event\":\"bar\"," + encode_bar(bar) + "}\n")) return false;
        }
        watermark = next;
        return write_record(prefix() + "\"event\":\"watermark\",\"ts_ns\":" + std::to_string(next) + "}\n");
    };
    while (true) {
        const uint64_t pos = read_pos_.load(std::memory_order_relaxed);
        if (pos == write_pos_.load(std::memory_order_acquire)) {
            if (config_.wall_clock && std::chrono::steady_clock::now() - last_watermark >= std::chrono::seconds(1)) {
                if (!emit_watermark()) return;
                last_watermark = std::chrono::steady_clock::now();
            }
            if (stopping_.load(std::memory_order_acquire)) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else {
            wire::MdL1Snapshot snapshot = queue_[pos % kCapacity];
            read_pos_.store(pos + 1, std::memory_order_release);
            if (config_.legacy_local_timestamps) {
                constexpr int64_t offset = 8 * 3600 * 1'000'000'000LL;
                snapshot.ts_ns = snapshot.ts_ns <= offset ? 0 : snapshot.ts_ns - offset;
            }
            for (const auto& bar : aggregator.on_snapshot(snapshot)) {
                if (!write_record(prefix() + "\"event\":\"bar\"," + encode_bar(bar) + "}\n")) return;
            }
            source_time = aggregator.last_event_time();
        }
        // fsync 只在后台线程执行；突然断电时最多丢失一个同步窗口，重放源数据修复。
        if (std::chrono::steady_clock::now() - last_sync >= std::chrono::seconds(1)) {
            if (::fsync(fd_) != 0) {
                failed_.store(true, std::memory_order_release);
                return;
            }
            last_sync = std::chrono::steady_clock::now();
        }
    }
    for (const auto& bar : aggregator.finish()) {
        if (!write_record(prefix() + "\"event\":\"bar\"," + encode_bar(bar) + "}\n")) return;
    }
    if (!write_record(prefix() + "\"event\":\"end\",\"aborted\":" + std::string(failed() ? "true" : "false") + ",\"rejected\":" +
                      std::to_string(aggregator.rejected_count()) + "}\n")) return;
    if (::fsync(fd_) != 0) failed_.store(true, std::memory_order_release);
}

bool BarPipeline::finish()
{
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable()) worker_.join();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    return !failed();
}
}  // namespace lumin::market_data
