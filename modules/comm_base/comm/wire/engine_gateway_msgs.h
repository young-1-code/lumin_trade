// 引擎<->网关 13 个线上消息结构(Spec §3.1/§3.2 逐字抄录):子单指令/回报/
// 预占/终止/控制,全部 pack(1) 压缩布局 + 尺寸冻结(LUMIN_POD_CHECK)。
// 字段名/顺序/类型以 Spec 为唯一权威,本文件不做任何「优化性」调整 ——
// 线上按字节整体搬运,任何字段漂移都是兼容性事故,只能在编译期暴露。
//
// 枚举值照 Spec 原数值,k 前缀命名;结构内枚举承载字段仍为 uint8_t
// (Spec 原文如此:线上是裸字节,enum class 只是发送侧的类型安全壳)。
// reserved 字段发送侧必须清零(Spec §1.3),接收侧不得解释其内容。

#pragma once

#include <cstdint>

#include "comm/wire/pod_check.h"

namespace lumin::wire {

// ---------------------------------------------------------------------------
// §3.1 枚举:子单指令/上报携带的类型与归因
// ---------------------------------------------------------------------------
enum class Side : uint8_t { kBuy = 1, kSell = 2 };
enum class OrdType : uint8_t {
    kLimit = 1,
    kMarketOpponent = 2,
    kMarketOwnBest = 3,
    kMarketBest5RemainCancel = 4,
    kMarketBest5RemainLimit = 5,
    // 2-5 = A股市价四式: 对手方最优/本方最优/五档即成剩撤/即成剩转限
};
enum class Biz : uint8_t {
    kSpot = 1,
    kFinBuy = 2,
    kSecSell = 3,
    kCollatBuy = 4,
    kCollatSell = 5,
    kBuyToCover = 6,
    kDirectRepay = 7,
    kFuture = 8,
};
enum class IntentSource : uint8_t {
    kGrid = 1,
    kFlat = 2,
    kProtect = 3,
    kCarry = 4,
    kManual = 5,
    kAlgoTwap = 6,
    kAlgoPov = 7,
    kAlgoVwap = 8,
    kAlgoSmart = 9,
    // 策略文档§3.4 对齐
};

// ---------------------------------------------------------------------------
// §3.1 引擎→网关:子单指令与上报(lumin.eng.evt)
// ---------------------------------------------------------------------------
#pragma pack(push, 1)

struct ChildOrderMsg {         // 96B  (msg_type 0x0101)
    uint64_t parent_id;        // 母单/T0 实例 ID(普通子单=0)
    uint64_t intent_id;        // 执行器意图 ID(IntentGuard 通过后分配, 撤补关联)
    uint64_t client_order_id;  // 引擎侧子单引用(§4 分配规则), 网关维护→ClOrdID 映射
    uint32_t acct_id;
    uint32_t prod_id;
    char symbol[16];
    uint8_t biz;     // Biz
    uint8_t side;    // Side
    uint8_t type;    // OrdType; 市价单 price 填保护限价(G2)
    uint8_t source;  // IntentSource, 审计归因(强平=Flat/Protect)
    int64_t
        price;  // 万分之一; Market* 为保护限价; 对手价/排队价是限价单的申报价选取策略(BFF/引擎按盘口算出), 不占类型枚举
    int64_t qty;            // 股/手
    uint8_t signal_id[16];  // 信号驱动时携带(§4.3), 全 0=非信号
    int64_t signal_ts_ns;   // 信号时间(去抖/归因), 0=无
    uint8_t position_flag;  // 期货开平: 0 现货/1 开/2 平/3 平今 — V1 引擎子单仅现货(T0), 字段为二期拆单期货子单预留
    uint8_t reserved[3];
};
LUMIN_POD_CHECK(ChildOrderMsg, 96);

struct ChildCancelMsg {  // 24B  (0x0102)
    uint64_t parent_id;
    uint64_t client_order_id;
    uint8_t reason;  // 1 档位追价 2 暂停收敛 3 终止 4 到期 ...
    uint8_t reserved[7];
};
LUMIN_POD_CHECK(ChildCancelMsg, 24);

struct CtrlAck {       // 24B  (0x0103, 引擎→网关) 对 ENTITY_CTRL 的受理回执
    uint64_t ctrl_id;  // 与 EntityCtrl.ctrl_id 配对, 经 query_gateway ReportStream 回 BFF
    uint64_t entity_id;
    uint8_t accepted;
    uint32_t err_code;  // 1xxxx 参数 / 40003 非法迁移(web终端§7.2)
    uint8_t reserved[3];
};
LUMIN_POD_CHECK(CtrlAck, 24);

struct ResvRequest {  // 52B  (0x0104, 引擎→网关) T0 实例预占/释放请求
    // 一次性母单不经本消息: 创建/改单的预占由网关在 EntityCtrl 受理时直接进行(§3.2)
    uint64_t parent_id;   // T0 实例 ID(常驻母单实体, 策略§2.4)
    uint64_t request_id;  // 幂等键(网关按 parent_id+request_id 去重)
    uint8_t kind;         // 1 资金 2 券源 3 保证金
    uint8_t op;           // 1 reserve 2 release 3 release_all
    uint8_t reason;       // 1 实例启动 2 stop 3 DAY_END 摘牌 4 次日重锚注册
    uint8_t reserved;
    int64_t qty;        // 券源/数量类(卖出方向)
    int64_t amount;     // 资金/保证金类, 万分之一(买入方向)
    int64_t price_ref;  // 参考价(锚价/最新价), 网关按风控§7.2 加容差后记账
    int64_t ts_ns;
};
LUMIN_POD_CHECK(ResvRequest, 52);

struct ParentStateMsg {   // 40B  (0x0105, 引擎→网关) 母单/实例状态机迁移上报
    uint64_t parent_id;   // WS parent.updated / t0.updated 的源头
    uint8_t state;        // 母单状态机 / T0 实例状态机枚举(策略§2.2)
    uint8_t term_reason;  // 终止原因: 1 人工 2 风控 3 到期 4 全部成交(产品文档§6)
    uint16_t flags;       // T0: DORMANT/CLOSE_ONLY 标记位(策略§2.2)
    uint32_t reserved32;
    int64_t filled_qty;      // 终态时最终已成交量
    int64_t avg_fill_price;  // 万分之一
    int64_t ts_ns;
};
LUMIN_POD_CHECK(ParentStateMsg, 40);

struct ProgressSnapshotMsg {  // 48B  (0x0106, 引擎→网关) 执行器 1s 进度快照(框架§3.4)
    uint64_t parent_id;
    int64_t target_qty;  // 母单总量; T0: 敞口上限 max_deviation_qty
    int64_t filled_qty;
    int64_t avg_fill_price;
    uint32_t progress_ppm;  // 时间进度偏差等衍生指标由 BFF 计算(策略§6.1)
    uint32_t reserved32;
    int64_t ts_ns;
};
LUMIN_POD_CHECK(ProgressSnapshotMsg, 48);

struct T0EventMsg {        // 84B  (0x0107, 引擎→网关) T0 信号解释/敞口上报
    uint64_t instance_id;  // t0_instance_id
    uint8_t evt;           // 2 信号解释 3 敞口快照(状态迁移用 ParentStateMsg, 不走本类型)
    uint8_t reserved[3];
    int64_t ts_ns;
    uint8_t signal_id[16];  // evt=2: 触发信号
    char symbol[16];
    int32_t direction;        // evt=2: 信号方向
    uint32_t confidence_ppm;  // evt=2
    uint32_t armed_mask;      // evt=2: 激活档位位图(低吸/高抛两侧, 2×band_levels 位)
    uint32_t reserved2;
    int64_t deviation_qty;  // evt=3: 当前偏离(±, 相对底仓基准)
    int64_t carry_qty;      // evt=3: 未收敛偏离(T+1 待回收, 策略§2.2)
};
LUMIN_POD_CHECK(T0EventMsg, 84);

// ---------------------------------------------------------------------------
// §3.2 网关→引擎:回报与控制(lumin.gw.reports)
// ---------------------------------------------------------------------------
enum class RptType : uint8_t {
    kAck = 1,
    kFill = 2,
    kCancelled = 3,
    kCancelRejected = 4,
    kRejected = 5,
    kRiskRejected = 6,
    kExpired = 7,
    // filled_qty==qty 的 Fill 即全部成交, 不单设类型
};

struct ExecutionReport {       // 124B (0x0201)
    uint64_t client_order_id;  // 引擎回查 O(1)
    uint64_t cl_ord_id;        // 网关全局委托号(§4.1), 账本/状态镜像/审计主键
    uint64_t parent_id;
    uint64_t report_seq;  // 柜台回报序号(幂等去重, 框架§2.2)
    char symbol[16];
    uint32_t acct_id;
    uint32_t prod_id;
    uint8_t rpt_type;  // RptType
    uint8_t biz;
    uint8_t side;
    uint8_t reject_source;   // 0=柜台/交易所 1=网关风控闸(GateResult)
    uint32_t err_code;       // 统一错误码段(风控§8.1; 柜台拒时为 2xxxx 映射码+原文走慢通道)
    int64_t price;           // Ack:委托价 Fill:本次成交价, 万分之一
    int64_t qty;             // Ack:委托量 Fill:本次成交量
    int64_t filled_qty;      // 累计已成交(含本次)
    int64_t avg_fill_price;  // 加权成交均价
    uint64_t fill_no;        // 柜台成交编号(Fill 时)
    int64_t ts_ns;           // 网关收到回报时刻
    int64_t exch_ts_ns;      // 柜台/交易所时间(无则 0)
    uint32_t reserved;
    // 柜台原始错误文本不上热路径: 原文由 query_gateway ReportStream 发 BFF, 引擎侧只认错误码
};
LUMIN_POD_CHECK(ExecutionReport, 124);

struct ResvEvent {       // 48B  (0x0202) 预占权威记账事件(风控§7.3); 引擎侧只读镜像
    uint64_t parent_id;  // 含 T0 实例(常驻母单实体)
    uint8_t kind;        // 1 资金 2 券源 3 保证金
    uint8_t evt;         // 1 reserve 2 consume 3 release 4 release_all(日终)
    uint16_t reserved16;
    int64_t delta;        // 本事件变化量(金额或数量)
    int64_t balance;      // 事件后预占余额(镜像对账用)
    uint32_t err_code;    // ResvRequest 被拒时 38xxx(响应 §3.1 请求)
    uint64_t request_id;  // 关联 ResvRequest(有则回填), 幂等对账
    int64_t ts_ns;
};
LUMIN_POD_CHECK(ResvEvent, 48);

struct TerminalCmd {     // 40B  (0x0203) 级联终止/禁开仓指令(盘中监控→引擎)
    uint64_t parent_id;  // scope=parent 时目标(含 T0 实例), 否则 0
    uint64_t event_id;   // 关联 RiskEvent(风控§8.2), 审计串接
    uint32_t acct_id;    // scope=acct/prod 时生效
    uint32_t prod_id;
    uint8_t rule;    // M1..M10/K2/K3 编号(风控§1.3)
    uint8_t action;  // D2/D3(风控§1.4)
    uint8_t scope;   // 1 parent 2 acct 3 prod 4 all
    uint8_t reserved;
    uint32_t reserved2;  // 预留 ≥4B(§1.4)
    int64_t ts_ns;
};
LUMIN_POD_CHECK(TerminalCmd, 40);

struct ResyncMark {         // 24B  (0x0206/0x0207) RESYNC 起止标记(§2.5)
    uint64_t boot_id;       // 触发本次 RESYNC 的引擎 boot_id
    uint32_t record_count;  // END 帧为记录数, BEGIN 为 0
    uint32_t reserved;
    int64_t ts_ns;
};
LUMIN_POD_CHECK(ResyncMark, 24);

struct GatewayAccountSessionReport {  // 168B (0x0208)
    uint64_t command_id;
    uint64_t request_id;
    uint64_t fund_account_id;
    uint16_t vendor;
    uint8_t asset_class;
    uint8_t state;
    uint32_t result_code;
    uint32_t vendor_error_code;
    uint32_t reserved;
    char message[128];
    int64_t ts_ns;
};
LUMIN_POD_CHECK(GatewayAccountSessionReport, 176);

// 实体控制转发(§3.2 正文):一次性复杂参数不变形长 —— 数值参数走定长参数槽,
// 超长参数走配置中心版本引用;amend 的 total_qty 携带修改后剩余目标量。
struct ParamSlot {  // 12B  算法/策略参数槽
    uint16_t key;   // §3.4 参数键分配表
    uint8_t vtype;  // 1 int 2 ppm 3 price4 4 qty
    uint8_t reserved;
    int64_t value;  // 按 vtype 定点编码(§1.3)
};
LUMIN_POD_CHECK(ParamSlot, 12);

struct EntityCtrl {      // 200B (0x0204)
    uint64_t ctrl_id;    // trade-manager 命令/请求关联 ID(回执配对)
    uint64_t entity_id;  // create: trade-manager 已分配的新 ID; 其余: 目标实体
    uint32_t acct_id;
    uint32_t prod_id;
    char symbol[16];
    uint8_t entity;  // 1 一次性母单 2 T0 实例
    uint8_t action;  // 1 create 2 start 3 pause 4 resume 5 stop 6 amend(T0 仅 2/3/4/5)
    uint8_t biz;
    uint8_t side;
    uint8_t algo;  // 算法枚举(TWAP/POV/VWAP/SMART; T0=0)
    uint8_t reserved[3];
    int64_t total_qty;  // 母单总量(T0=0)
    int64_t price_lo;   // 价格约束带(T0=0)
    int64_t price_hi;
    int64_t time_start_ns;  // 执行时间窗
    int64_t time_end_ns;
    uint64_t oper_id;         // 操作人(审计透传)
    uint64_t config_version;  // 参数走配置中心时的版本引用(0=不用)
    ParamSlot params[8];
};
LUMIN_POD_CHECK(EntityCtrl, 200);

#pragma pack(pop)

}  // namespace lumin::wire
