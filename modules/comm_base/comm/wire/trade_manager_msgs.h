// trade-manager 南向命令结构。
//
// 命令先写入 trade-manager 的持久化 outbox，再由 dispatcher 投递到
// byte_channel。结构只承载跨进程需要的固定宽度字段，不携带字符串对象、指针
// 或柜台凭据；reserved 必须由发送侧保持为 0。

#pragma once

#include <cstdint>

#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/pod_check.h"

namespace lumin::wire {

enum class TradeCommandSource : uint8_t {
    kWeb = 1,
    kExternal = 2,
    kRecovery = 3,
};

#pragma pack(push, 1)

struct TradeOrderCommand {  // 112B, trade-manager -> trade_gateway
    uint64_t command_id;       // trade_command 主键
    uint64_t order_id;         // trade_order 主键
    uint64_t parent_id;        // 母单/T0 实例;普通委托为 0
    uint64_t client_order_id;  // 普通委托由 manager 分配;策略子单由引擎分配
    uint64_t request_id;       // 外部请求关联号
    uint64_t idempotency_hash; // 幂等键摘要,不传明文
    uint32_t acct_id;
    uint32_t prod_id;
    char symbol[16];
    uint8_t biz;
    uint8_t side;
    uint8_t type;
    uint8_t source;  // TradeCommandSource
    uint8_t position_flag;
    uint8_t reserved8[3];
    int64_t price;
    int64_t qty;
    int64_t ts_ns;
    uint64_t reserved64;
};
LUMIN_POD_CHECK(TradeOrderCommand, 112);

struct TradeCancelCommand {  // 56B, trade-manager -> trade_gateway
    uint64_t command_id;
    uint64_t order_id;
    uint64_t client_order_id;
    uint64_t cl_ord_id;
    uint64_t request_id;
    uint64_t idempotency_hash;
    uint8_t reason;
    uint8_t reserved[7];
};
LUMIN_POD_CHECK(TradeCancelCommand, 56);

struct TradeEntityCommand {  // 224B, trade-manager -> strategy_engine
    uint64_t command_id;
    uint64_t request_id;
    uint64_t idempotency_hash;
    EntityCtrl control;
};

struct TradeAccountLoginCommand {  // 300B, trade-manager -> trade_gateway
    uint64_t command_id;
    uint64_t request_id;
    uint64_t idempotency_hash;
    uint64_t fund_account_id;
    uint16_t vendor;
    uint8_t asset_class;
    uint8_t reserved8;
    char user_id[32];
    char password[64];
    char branch_id[32];
    char broker_id[32];
    char server[64];
    char auth_code[32];
    int64_t ts_ns;
};
LUMIN_POD_CHECK(TradeAccountLoginCommand, 300);

struct TradeAccountLogoutCommand {  // 32B, trade-manager -> trade_gateway
    uint64_t command_id;
    uint64_t request_id;
    uint64_t fund_account_id;
    uint16_t vendor;
    uint8_t asset_class;
    uint8_t reserved8[5];
};
LUMIN_POD_CHECK(TradeAccountLogoutCommand, 32);
LUMIN_POD_CHECK(TradeEntityCommand, 224);

#pragma pack(pop)

}  // namespace lumin::wire
