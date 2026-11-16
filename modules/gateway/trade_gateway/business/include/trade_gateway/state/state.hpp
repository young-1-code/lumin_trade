#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "lumin/redis/cache.hpp"
#include "trade_gateway/domain/domain.hpp"

namespace lumin::trade_gateway {

// Redis 中保存的是当前状态快照；事件名随快照保存，便于监控和排查。
// 恢复只读取快照，不扫描事件历史。
enum class StateEvent : uint8_t {
    kNone = 0,
    kOrderAccepted = 1,
    kOrderSent = 2,
    kOrderAcked = 3,
    kOrderRejected = 4,
    kFillReceived = 5,
    kCancelRequested = 6,
    kCancelled = 7,
    kCancelRejected = 8,
};

struct StateSnapshot {
    static constexpr uint32_t kVersion = 1;

    uint32_t version{kVersion};
    uint64_t revision{0};
    uint64_t next_cl_ord_id{1};
    uint64_t gateway_seq{0};
    StateEvent last_event{StateEvent::kNone};
    std::unordered_map<uint64_t, Order> orders;
    std::unordered_map<std::string, uint64_t> idempotency;
    std::unordered_set<uint64_t> processed_reports;
};

class IStateStore {
 public:
    virtual ~IStateStore() = default;

    // 空库是成功恢复；Redis 不可读或快照损坏时返回 false。
    virtual bool load(StateSnapshot&) = 0;

    // 成功返回表示 Redis 已确认该版本，核心才可以应用对应内存变更。
    virtual bool commit(const StateSnapshot&) = 0;
};

// 仅用于未接入 Redis 的单元测试和开发默认构造。生产网关应注入 RedisStateStore。
class MemoryStateStore final : public IStateStore {
 public:
    bool load(StateSnapshot& snapshot) override
    {
        snapshot = snapshot_;
        return true;
    }

    bool commit(const StateSnapshot& snapshot) override
    {
        snapshot_ = snapshot;
        return true;
    }

 private:
    StateSnapshot snapshot_;
};

// 通过工程内 lumin::redis::RedisCache 保存网关状态。快照使用单个 Redis
// string key，单次 SET 是提交边界，避免订单、幂等索引和序号分步写入造成
// 恢复时看到半个状态；每次提交还会写入一个 revision 事件键供慢路径投影。
// RedisCache 的 put_sync 会先等待 Client 成功，再更新本地缓存；它与普通
// 缓存的异步 put 路径互不混用。
class RedisStateStore final : public IStateStore {
 public:
    explicit RedisStateStore(lumin::redis::RedisCache& cache, std::string key = "state")
        : cache_(cache), key_(std::move(key))
    {}

    bool load(StateSnapshot&) override;
    bool commit(const StateSnapshot&) override;

 private:
    lumin::redis::RedisCache& cache_;
    std::string key_;
};

}  // namespace lumin::trade_gateway
