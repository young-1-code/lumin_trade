// trade-manager 的领域命令、订单和 outbox 数据类型。
//
// 这些类型只在进程内部使用；跨进程数据必须使用 comm/wire 下的固定宽度
// 结构。类中的 std::string/std::array 不直接进入 byte_channel。

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/trade_manager_msgs.h"

namespace lumin::trade_manager {

inline constexpr int kTmErrInvalidArgument = 52001;
inline constexpr int kTmErrDuplicate = 52002;
inline constexpr int kTmErrNotFound = 52003;
inline constexpr int kTmErrConflict = 52004;
inline constexpr int kTmErrNoData = 52005;
inline constexpr int kTmErrRepository = 52006;
inline constexpr int kTmErrUnsupported = 52007;

enum class TradeCommandKind : uint8_t {
    kOrder = 1,
    kCancel = 2,
    kEntity = 3,
};

enum class TradeRoute : uint8_t {
    kGateway = 1,
    kStrategy = 2,
    kT0 = 3,
};

enum class CommandState : uint8_t {
    kPersisted = 1,
    kDispatchPending = 2,
    kDispatched = 3,
    kAccepted = 4,
    kRejected = 5,
};

enum class OrderKind : uint8_t {
    kOrdinary = 1,
    kParent = 2,
    kChild = 3,
    kT0 = 4,
};

enum class OrderState : uint8_t {
    kPending = 1,
    kAcked = 2,
    kPartFilled = 3,
    kFilled = 4,
    kCancelled = 5,
    kRejected = 6,
    kExpired = 7,
};

enum class OutboxState : uint8_t {
    kPending = 1,
    kDispatching = 2,
    kDispatched = 3,
    kRetry = 4,
};

struct TradeCommand {
    uint64_t command_id = 0;
    uint64_t request_id = 0;
    uint64_t idempotency_hash = 0;
    uint64_t order_id = 0;
    uint64_t parent_id = 0;
    TradeCommandKind kind = TradeCommandKind::kOrder;
    TradeRoute route = TradeRoute::kGateway;
    CommandState state = CommandState::kPersisted;
    uint8_t reserved = 0;
    int64_t created_ts_ns = 0;
};

struct CommandAck {
    uint64_t command_id = 0;
    uint64_t order_id = 0;
    uint64_t parent_id = 0;
    uint64_t request_id = 0;
    uint64_t idempotency_hash = 0;
    CommandState state = CommandState::kPersisted;
    uint8_t duplicate = 0;
    int32_t error_code = 0;
    int64_t accepted_ts_ns = 0;
};

struct TradeOrder {
    uint64_t order_id = 0;
    uint64_t parent_id = 0;
    uint64_t client_order_id = 0;
    uint64_t cl_ord_id = 0;
    uint32_t acct_id = 0;
    uint32_t prod_id = 0;
    std::string symbol;
    OrderKind kind = OrderKind::kOrdinary;
    OrderState state = OrderState::kPending;
    uint8_t biz = 0;
    uint8_t side = 0;
    uint8_t type = 0;
    int64_t price = 0;
    int64_t qty = 0;
    int64_t filled_qty = 0;
    int64_t avg_fill_price = 0;
    uint64_t version = 0;
    int64_t created_ts_ns = 0;
    int64_t updated_ts_ns = 0;
};

struct TradeOrderEvent {
    uint64_t event_id = 0;
    uint64_t order_id = 0;
    uint64_t parent_id = 0;
    uint64_t client_order_id = 0;
    uint64_t report_seq = 0;
    uint64_t version = 0;
    OrderState state = OrderState::kPending;
    uint8_t event_kind = 0;
    int64_t price = 0;
    int64_t qty = 0;
    int64_t filled_qty = 0;
    int64_t avg_fill_price = 0;
    int64_t ts_ns = 0;
};

struct LedgerEntry {
    uint64_t event_id = 0;
    uint64_t order_id = 0;
    uint64_t parent_id = 0;
    uint32_t acct_id = 0;
    uint32_t prod_id = 0;
    uint8_t kind = 0;  // 1资金, 2持仓, 3手续费, 4预占
    int64_t amount = 0;
    int64_t quantity = 0;
    int64_t price = 0;
    int64_t ts_ns = 0;
};

// byte_channel 只传 POD。256B 上限覆盖当前三种命令体，避免 outbox dispatcher
// 在热路径为 payload 反复分配内存。
inline constexpr size_t kMaxOutboxPayload = 256;

// A dispatcher may crash after claiming a row and before acknowledging the
// send.  Keep the claim leased so a later worker can safely reclaim it and
// retry the byte_channel delivery.  The transport is at-least-once and the
// downstream consumers deduplicate by command/client id.
inline constexpr int64_t kTmDispatchLeaseNs = 30'000'000'000LL;

inline int64_t dispatch_lease_deadline(int64_t now_ns)
{
    if (now_ns > std::numeric_limits<int64_t>::max() - kTmDispatchLeaseNs) {
        return std::numeric_limits<int64_t>::max();
    }
    return now_ns + kTmDispatchLeaseNs;
}

struct OutboxRecord {
    uint64_t outbox_id = 0;
    uint64_t command_id = 0;
    uint64_t order_id = 0;
    uint64_t request_id = 0;
    TradeCommandKind kind = TradeCommandKind::kOrder;
    TradeRoute route = TradeRoute::kGateway;
    uint16_t msg_type = 0;
    OutboxState state = OutboxState::kPending;
    uint32_t attempts = 0;
    int32_t last_error = 0;
    int64_t next_attempt_ts_ns = 0;
    uint16_t payload_size = 0;
    std::array<uint8_t, kMaxOutboxPayload> payload{};
};

// 将固定宽度 symbol 转成业务字符串。发送侧应保证 symbol 以 NUL 结尾；读取侧
// 仍按容量截断，避免异常帧把缺少 NUL 的数组传给 strlen。
inline std::string read_symbol(const char* value, size_t capacity)
{
    if (value == nullptr || capacity == 0) return {};
    size_t length = 0;
    while (length < capacity && value[length] != '\0') ++length;
    return std::string(value, length);
}

inline uint64_t frame_event_id(uint32_t src_id, uint64_t seq)
{
    return (static_cast<uint64_t>(src_id) << 56) ^ seq;
}

inline uint64_t frame_event_id(uint32_t src_id, uint64_t seq, uint64_t ts_ns)
{
    // seq 会在生产者重启后重新从 1 开始；把同一帧的 epoch 时间带入事件键，
    // 避免新 boot 的 seq 与旧 boot 碰撞。多个订阅者看到相同 header，因此键仍一致。
    uint64_t value = seq ^ (ts_ns + 0x9E3779B97F4A7C15ULL + (seq << 6) + (seq >> 2));
    value ^= static_cast<uint64_t>(src_id) * 0xD6E8FEB86659FD93ULL;
    return value == 0 ? 1 : value;
}

}  // namespace lumin::trade_manager
