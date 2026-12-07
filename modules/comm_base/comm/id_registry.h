// 标识符与分配表单一事实源(Spec §9:取值分配表集中于本文件,禁止散落魔法数)。
// 纯头文件、全 constexpr:三核心进程共用的契约常量,编译期可用、零运行时开销。

#pragma once

#include <cstdint>

namespace lumin::comm {

// Internal account identifiers occupy the high 16 bits of order and parent
// identifiers. The architecture reserves the range 1..4096 so bit 63 remains
// clear and the ordinary ID space cannot overlap T0 instance IDs.
inline constexpr uint32_t kMaxInternalAccountId = 4096;

// ---------------------------------------------------------------------------
// msg_type 分配表(Spec §2.3):帧头 16bit,按通道方向分段(0x01xx 引擎→网关 /
// 0x02xx 网关→引擎 / 0x03xx 行情扇出),新增只在所属段顺延,跨段复用禁止。
// 网关拆分后 0x02xx 与 0x0105-0x0107 仅做线级投影,不新增类型。
// ---------------------------------------------------------------------------
enum class MsgType : uint16_t {
    kHeartbeat = 0x0001,         // 全部通道,1s 心跳,boot_id 变化=生产者重启
    kChildOrder = 0x0101,        // lumin.eng.evt,引擎子单指令
    kChildCancel = 0x0102,       // lumin.eng.evt,引擎撤单指令
    kCtrlAck = 0x0103,           // lumin.eng.evt,终端指令回执
    kResvRequest = 0x0104,       // lumin.eng.evt,预占请求
    kParentState = 0x0105,       // lumin.eng.evt,母单状态变更
    kProgressSnapshot = 0x0106,  // lumin.eng.evt,执行器 1s 进度快照
    kT0Event = 0x0107,           // strategy/t0 event stream,T0 实例事件
    kExecReport = 0x0201,        // lumin.gw.reports,柜台执行回报
    kResvEvent = 0x0202,         // lumin.gw.reports,预占权威记账事件
    kTerminalCmd = 0x0203,       // lumin.gw.reports,终端指令(急停等)
    kEntityCtrl = 0x0204,        // lumin.gw.reports,母单/T0 实体控制
    kResyncBegin = 0x0206,       // lumin.gw.reports,RESYNC 起始标记
    kResyncEnd = 0x0207,         // lumin.gw.reports,RESYNC 结束标记
    kGatewayAccountSessionReport = 0x0208, // lumin.gw.reports,账户会话回报
    kMdL1Snapshot = 0x0301,      // lumin.md.snapshot,L1 快照
    kMdSignal = 0x0302,          // lumin.md.signal,AI 信号
    kMdStatus = 0x0303,          // lumin.md.snapshot,行情通道状态
    kTradeOrderCommand = 0x0401, // lumin.tm.gateway.cmd,普通委托
    kTradeCancelCommand = 0x0402, // lumin.tm.gateway.cmd,撤单
    kTradeEntityCommand = 0x0403, // lumin.tm.strategy.cmd,母单/T0 控制
    kTradeAccountLoginCommand = 0x0404, // lumin.tm.gateway.cmd,账户登录
    kTradeAccountLogoutCommand = 0x0405, // lumin.tm.gateway.cmd,账户登出
};

// ---------------------------------------------------------------------------
// src_id(Spec §2.2):帧头发送进程实例 ID,盘前按角色静态分配;消费端用于
// 区分帧来源(如心跳 boot_id 变化判生产者重启)。
// ---------------------------------------------------------------------------
inline constexpr uint32_t kSrcGateway = 0;       // trade_gateway;4 预留 query_gateway(仅消费)
inline constexpr uint32_t kSrcEngine = 1;        // 策略引擎;5 预留 T0;4 预留 query_gateway(仅消费)
inline constexpr uint32_t kSrcMdGateway = 2;     // 行情网关;4 预留 query_gateway(仅消费)
inline constexpr uint32_t kSrcTradeManager = 3; // trade-manager;只发布命令
inline constexpr uint32_t kSrcT0 = 5;            // 独立 T0 策略进程

// ---------------------------------------------------------------------------
// 通信层错误码(Spec §8):5xxxx 系统异常段内的 51xxx 通信子段;可失败函数
// 返回 int(0 成功),通信类失败统一取本段值,禁止散落魔法数。
// ---------------------------------------------------------------------------
inline constexpr int kErrChannelUnavailable = 51001;   // 通道不可用
inline constexpr int kErrChannelTimeout = 51002;       // 通道超时
inline constexpr int kErrFrameCheck = 51003;           // 帧校验失败(magic/crc)
inline constexpr int kErrVersionIncompatible = 51004;  // 帧版本不兼容(拒绝启动)
inline constexpr int kErrSeqHole = 51005;              // 序列空洞(丢帧审计事件)
inline constexpr int kErrInvalidSubscription = 51006;  // 订阅非法(非法 topic/参数)

// ---------------------------------------------------------------------------
// 参数键分配表(Spec §3.4 ParamSlot.key):算法参数槽定长键,T0 参数走配置
// 中心版本引用不占槽(无 13xx)。新增键登记评审后在此顺延。
// ---------------------------------------------------------------------------
enum class ParamKey : uint16_t {
    kSliceInterval = 1001,     // 通用,切片周期 int(ms)
    kMaxOrderPerSlice = 1002,  // 通用,单片笔数上限 int
    kPriceProtect = 1003,      // 通用,限价保护带 ppm
    kCatchupMode = 1004,       // 通用,落后追赶 int
    kJitterPct = 1101,         // TWAP,片量抖动 ppm
    kParticipation = 1201,     // POV,参与率 ppm
    kDepthCap = 1202,          // POV,盘口深度占比上限 ppm
};

// ---------------------------------------------------------------------------
// u64 标识符契约。母单、普通订单、子单和 T0 实例都使用非负 64 位值；
// 新生成的业务 ID 由 comm/snowflake_id.h 提供的 SnowflakeIdGenerator 产生。
// 旧的组包函数保留用于读取历史数据和兼容线协议，不再用于新建订单。
// ---------------------------------------------------------------------------

// parse_id64 的解桶结果:与 make_cl_ord_id 的位段一一对应
struct IdParts {
    uint16_t acct_id;    // [63:48] 内部账户 ID(≤4096)
    uint16_t date_days;  // [47:32] 自 1970-01-01 起天数
    uint32_t seq;        // [31:00] 账户×日 委托序号
};

// 历史 ClOrdID 组包:[63:48]acct | [47:32]date | [31:0]seq。
constexpr uint64_t make_cl_ord_id(uint16_t acct_id, uint16_t date_days, uint32_t seq)
{
    return (static_cast<uint64_t>(acct_id) << 48) | (static_cast<uint64_t>(date_days) << 32) |
           static_cast<uint64_t>(seq);
}

// 解桶:ClOrdID 与 parent_id 同布局共用;client_order_id 高位为 0 也可安全
// 解出(acct_id==0),供账本统一分桶
constexpr IdParts parse_id64(uint64_t id)
{
    return IdParts{
        static_cast<uint16_t>((id >> 48) & 0xFFFFu),
        static_cast<uint16_t>((id >> 32) & 0xFFFFu),
        static_cast<uint32_t>(id & 0xFFFFFFFFu),
    };
}

// 历史 parent_id 组包，与 ClOrdID 同式。
constexpr uint64_t make_parent_id(uint16_t acct_id, uint16_t date_days, uint32_t seq)
{
    return make_cl_ord_id(acct_id, date_days, seq);
}

// client_order_id 组包(引擎侧子单引用):无 acct 段,高位 [63:48] 恒 0;
// seq 为引擎内单调序,崩溃恢复从 WAL 末值续号(§4.2 日内重启不归零)
constexpr uint64_t make_client_order_id(uint16_t date_days, uint32_t seq)
{
    return (static_cast<uint64_t>(date_days) << 32) | static_cast<uint64_t>(seq);
}

// t0_instance_id 组包(配置中心分配):[63]=1 | [62:48] 默认保留 0 | [47:32]
// 创建日 | [31:0] 实例序号;ID 跨日稳定,创建日仅记录来源。trade-manager
// MVP 使用带 account_id 的重载，把账户编码到 [62:48]，保证账户级序号分配器
// 生成的实例号在全局仍然唯一；配置中心生成的旧 ID 继续使用两参数版本。
constexpr uint64_t make_t0_instance_id(uint16_t created_date_days, uint32_t cfg_seq)
{
    // 只动 bit63,保留段 [62:48] 由入参右移自然落在 [47:32] 而不越界
    constexpr uint64_t kT0FlagBit = static_cast<uint64_t>(1) << 63;
    return kT0FlagBit | (static_cast<uint64_t>(created_date_days) << 32) | static_cast<uint64_t>(cfg_seq);
}

constexpr uint64_t make_t0_instance_id(uint16_t account_id,
                                       uint16_t created_date_days,
                                       uint32_t cfg_seq)
{
    constexpr uint64_t kT0FlagBit = static_cast<uint64_t>(1) << 63;
    constexpr uint64_t kAccountMask = 0x7FFFULL;
    return kT0FlagBit | ((static_cast<uint64_t>(account_id) & kAccountMask) << 48) |
           (static_cast<uint64_t>(created_date_days) << 32) | static_cast<uint64_t>(cfg_seq);
}

// 判型:预占表/G6 集合按裸 u64 键时,以此区分母单 ID 与 T0 实例 ID
constexpr bool is_t0_instance_id(uint64_t id)
{
    return (id >> 63) != 0;
}

// epoch ns -> 自 1970-01-01 起天数:日期位只隔离跨日,UTC 向下取整;
// u16 可用至 2149 年(§4.2)
constexpr uint16_t date_days_from_epoch_ns(int64_t epoch_ns)
{
    constexpr int64_t kNsPerDay = 86'400'000'000'000LL;
    return static_cast<uint16_t>(epoch_ns / kNsPerDay);
}

}  // namespace lumin::comm
