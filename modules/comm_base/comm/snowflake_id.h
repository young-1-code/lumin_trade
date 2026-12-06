// 64 位 Snowflake 标识符生成器。
//
// 布局（最高位始终为 0，可安全存入 signed int64）：
//   [62:22] 41 位毫秒时间戳（相对 2020-01-01 UTC）
//   [21:12] 10 位 worker id
//   [11:00] 12 位毫秒内序号
//
// worker id 必须由部署配置保证实例间唯一。默认值可以通过环境变量配置：
//   LUMIN_ID_WORKER_ID
//   LUMIN_PARENT_ID_WORKER_ID / LUMIN_CHILD_ID_WORKER_ID /
//   LUMIN_T0_CHILD_ID_WORKER_ID（角色专用，优先级更高）
// 生成器会处理系统时钟回拨，并在同一毫秒序号耗尽时等待下一毫秒。

#pragma once

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <thread>

namespace lumin::comm {

class SnowflakeIdGenerator final {
public:
    static constexpr uint16_t kMaxWorkerId = 1023;
    static constexpr uint16_t kMaxSequence = 4095;
    static constexpr int64_t kEpochMs = 1'577'836'800'000LL;  // 2020-01-01 UTC

    explicit SnowflakeIdGenerator(uint16_t worker_id = 0)
        : worker_id_(worker_id & kMaxWorkerId),
          last_timestamp_ms_(current_ms()),
          // Starting at the end of the current millisecond forces the first
          // ID after a fast process restart into the next millisecond.
          sequence_(kMaxSequence) {}

    // 从角色专用环境变量读取 worker id；不存在或非法时使用 common_env，
    // 再回退到 fallback。非法配置不会让进程悄悄生成一个不可预期的 ID。
    static SnowflakeIdGenerator from_env(uint16_t fallback,
                                         const char* role_env = nullptr,
                                         const char* common_env = "LUMIN_ID_WORKER_ID")
    {
        uint16_t worker = fallback;
        if (const auto parsed = env_worker_id(role_env); parsed.has_value()) {
            worker = *parsed;
        } else if (const auto parsed_common = env_worker_id(common_env); parsed_common.has_value()) {
            worker = *parsed_common;
        }
        return SnowflakeIdGenerator(worker);
    }

    uint16_t worker_id() const noexcept { return worker_id_; }

    uint64_t next()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        int64_t now = current_ms();
        if (now < last_timestamp_ms_) {
            // 继续使用上一次时间戳，避免回拨造成重复；真实时间追上后再恢复。
            now = last_timestamp_ms_;
        }
        if (now == last_timestamp_ms_) {
            if (sequence_ == kMaxSequence) {
                do {
                    std::this_thread::yield();
                    now = current_ms();
                } while (now <= last_timestamp_ms_);
                sequence_ = 0;
            } else {
                ++sequence_;
            }
        } else {
            sequence_ = 0;
        }
        last_timestamp_ms_ = now;
        return encode(now, worker_id_, sequence_);
    }

    // 从持久化快照恢复生成器的水位。只接受本 worker 的 ID；其他 worker
    // 的快照不会污染当前实例的序号。
    void observe(uint64_t id)
    {
        // Legacy T0 instance/child IDs used bit 63 as a type marker. They
        // remain readable, but must never be interpreted as Snowflake state.
        if ((id >> 63) != 0) return;
        const uint16_t worker = static_cast<uint16_t>((id >> 12) & kMaxWorkerId);
        if (worker != worker_id_) return;
        const int64_t timestamp = kEpochMs +
                                  static_cast<int64_t>((id >> 22) & ((uint64_t{1} << 41) - 1));
        const uint16_t sequence = static_cast<uint16_t>(id & kMaxSequence);
        std::lock_guard<std::mutex> lock(mutex_);
        if (timestamp > last_timestamp_ms_ ||
            (timestamp == last_timestamp_ms_ && sequence > sequence_)) {
            last_timestamp_ms_ = timestamp;
            sequence_ = sequence;
        }
    }

    uint64_t last() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (last_timestamp_ms_ <= 0) return 0;
        return encode(last_timestamp_ms_, worker_id_, sequence_);
    }

    static constexpr uint64_t encode(int64_t timestamp_ms, uint16_t worker_id, uint16_t sequence)
    {
        const uint64_t relative = timestamp_ms >= kEpochMs
                                      ? static_cast<uint64_t>(timestamp_ms - kEpochMs)
                                      : 0;
        return ((relative & ((uint64_t{1} << 41) - 1)) << 22) |
               ((static_cast<uint64_t>(worker_id) & kMaxWorkerId) << 12) |
               (static_cast<uint64_t>(sequence) & kMaxSequence);
    }

private:
    static int64_t current_ms()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::system_clock::now().time_since_epoch())
            .count();
    }

    static std::optional<uint16_t> env_worker_id(const char* name)
    {
        if (name == nullptr || *name == '\0') return std::nullopt;
        const char* value = std::getenv(name);
        if (value == nullptr || *value == '\0') return std::nullopt;
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(value, &end, 10);
        if (end == value || *end != '\0' || parsed > kMaxWorkerId) return std::nullopt;
        return static_cast<uint16_t>(parsed);
    }

    uint16_t worker_id_{0};
    mutable std::mutex mutex_;
    int64_t last_timestamp_ms_{-1};
    uint16_t sequence_{0};
};

}  // namespace lumin::comm
