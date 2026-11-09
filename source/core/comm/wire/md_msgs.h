// 行情网关扇出线上消息结构(Spec §3.3 逐字抄录):盘口档位/L1 快照/模型信号/
// 通道级状态,全部 pack(1) 压缩布局 + 尺寸冻结(LUMIN_POD_CHECK)。
// 字段名/顺序/类型以 Spec 为唯一权威,本文件不做任何「优化性」调整 ——
// 线上按字节整体搬运,任何字段漂移都是兼容性事故,只能在编译期暴露。
//
// status_flags 位定义以枚举承载(MdSnapshotFlags),结构内字段仍为 uint16_t
// (Spec 原文如此:线上是裸字节,enum class 只是使用侧的类型安全壳)。
// reserved 字段发送侧必须清零(Spec §1.3),接收侧不得解释其内容。

#pragma once

#include <cstdint>

#include "comm/wire/pod_check.h"

namespace lumin::wire {

// ---------------------------------------------------------------------------
// §3.3 status_flags 位定义(MdL1Snapshot.status_flags / 消费端按位解释)
// ---------------------------------------------------------------------------
enum class MdSnapshotFlags : uint16_t {
    kSuspended = 1 << 0,       // 停牌
    kAuction = 1 << 1,         // 集合竞价
    kAtUpperLimit = 1 << 2,    // 已涨停
    kAtLowerLimit = 1 << 3,    // 已跌停
    kStatic = 1 << 4,          // 静止标记(M5 检测结果随快照下发)
    kSourceDegraded = 1 << 5,  // 源降级
};

// ---------------------------------------------------------------------------
// §3.3 行情网关扇出(lumin.md.*)
// ---------------------------------------------------------------------------
#pragma pack(push, 1)

struct PriceLevel {  // 16B  档位(一~五档买卖通用)
    int64_t price;   // 万分之一
    int64_t qty;     // 股
};
LUMIN_POD_CHECK(PriceLevel, 16);

struct MdL1Snapshot {       // 276B (msg_type 0x0301)
    char symbol[16];        // 裸代码无交易所后缀(§3.3 编码规范), 右补 '\0'
    uint64_t md_seq;        // 行情网关内标的级单调序(丢帧/静止检测)
    int64_t ts_ns;          // 行情源时间戳
    int64_t recv_ts_ns;     // 网关接收时刻(延迟归因)
    int64_t last;           // 最新价, 万分之一
    int64_t open;           // 今开
    int64_t high;           // 最高
    int64_t low;            // 最低
    int64_t pre_close;      // 昨收
    int64_t upper_limit;    // 涨停价(G2 直接使用)
    int64_t lower_limit;    // 跌停价
    int64_t total_volume;   // 当日累计成交量(POV 差分口径, 策略§4.3)
    int64_t total_amount;   // 当日累计成交额
    PriceLevel bids[5];     // 一~五档买
    PriceLevel asks[5];     // 一~五档卖
    uint16_t status_flags;  // MdSnapshotFlags 位组合(Spec §3.3 位定义)
    uint16_t reserved;
};
LUMIN_POD_CHECK(MdL1Snapshot, 276);

struct MdSignal {             // 80B  (msg_type 0x0302)
    uint8_t signal_id[16];    // §4.3 定长信号 ID(16 字节二进制)
    char symbol[16];          // 裸代码
    int64_t ts_ns;            // 模型信号时间(网关已过时效校验)
    int64_t recv_ts_ns;       // 网关接收时刻
    int32_t direction;        // -1/0/1
    uint32_t confidence_ppm;  // 置信度 ×1e6(驱动倾斜, 定点)
    float score;              // 归因用, §1.3
    char model_version[16];   // 网关已过白名单校验
    uint8_t source;           // 1 timing 2 cross(路由与权重区分)
    uint8_t reserved[3];
};
LUMIN_POD_CHECK(MdSignal, 80);

struct MdStatus {     // 36B  (msg_type 0x0303) 行情通道级状态
    char symbol[16];  // 空=通道级消息
    uint16_t status;  // 1 源切换 2 源降级 3 静止解除 ...
    uint16_t reserved;
    uint64_t md_seq;
    int64_t ts_ns;
};
LUMIN_POD_CHECK(MdStatus, 36);

#pragma pack(pop)

}  // namespace lumin::wire
