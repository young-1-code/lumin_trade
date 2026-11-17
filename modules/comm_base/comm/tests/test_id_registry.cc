// id_registry 数值冻结回归:枚举/错误码/参数键逐值比对 Spec 分配表,
// 防止后续演化误改任何已上线数值(§8 登记表唯一分配);位布局函数验证
// 往返一致与 t0/parent 空间隔离(§4.2)。

#include <cassert>
#include <cstdint>

#include "comm/id_registry.h"

namespace {

// enum class 不做隐式转换,统一经此取底层数值参与比较
constexpr uint16_t mt(lumin::comm::MsgType t)
{
    return static_cast<uint16_t>(t);
}

constexpr uint16_t pk(lumin::comm::ParamKey k)
{
    return static_cast<uint16_t>(k);
}

}  // namespace

int main()
{
    using namespace lumin::comm;

    // Spec §2.3:20 个 msg_type 逐值冻结
    assert(mt(MsgType::kHeartbeat) == 0x0001);
    assert(mt(MsgType::kChildOrder) == 0x0101);
    assert(mt(MsgType::kChildCancel) == 0x0102);
    assert(mt(MsgType::kCtrlAck) == 0x0103);
    assert(mt(MsgType::kResvRequest) == 0x0104);
    assert(mt(MsgType::kParentState) == 0x0105);
    assert(mt(MsgType::kProgressSnapshot) == 0x0106);
    assert(mt(MsgType::kT0Event) == 0x0107);
    assert(mt(MsgType::kExecReport) == 0x0201);
    assert(mt(MsgType::kResvEvent) == 0x0202);
    assert(mt(MsgType::kTerminalCmd) == 0x0203);
    assert(mt(MsgType::kEntityCtrl) == 0x0204);
    assert(mt(MsgType::kResyncBegin) == 0x0206);
    assert(mt(MsgType::kResyncEnd) == 0x0207);
    assert(mt(MsgType::kMdL1Snapshot) == 0x0301);
    assert(mt(MsgType::kMdSignal) == 0x0302);
    assert(mt(MsgType::kMdStatus) == 0x0303);
    assert(mt(MsgType::kTradeOrderCommand) == 0x0401);
    assert(mt(MsgType::kTradeCancelCommand) == 0x0402);
    assert(mt(MsgType::kTradeEntityCommand) == 0x0403);

    // Spec §2.2 src_id:盘前按进程角色静态分配
    assert(kSrcGateway == 0);
    assert(kSrcEngine == 1);
    assert(kSrcMdGateway == 2);
    assert(kSrcTradeManager == 3);

    // Spec §8:通信层错误码归 51xxx 段
    assert(kErrChannelUnavailable == 51001);
    assert(kErrChannelTimeout == 51002);
    assert(kErrFrameCheck == 51003);
    assert(kErrVersionIncompatible == 51004);
    assert(kErrSeqHole == 51005);
    assert(kErrInvalidSubscription == 51006);

    // Spec §3.4:参数键分配表(T0 不占槽,无 13xx 键)
    assert(pk(ParamKey::kSliceInterval) == 1001);
    assert(pk(ParamKey::kMaxOrderPerSlice) == 1002);
    assert(pk(ParamKey::kPriceProtect) == 1003);
    assert(pk(ParamKey::kCatchupMode) == 1004);
    assert(pk(ParamKey::kJitterPct) == 1101);
    assert(pk(ParamKey::kParticipation) == 1201);
    assert(pk(ParamKey::kDepthCap) == 1202);

    // Spec §4.2:ClOrdID 位布局 [63:48]acct | [47:32]date | [31:0]seq 往返
    constexpr uint64_t cl_ord_id = make_cl_ord_id(0x1234, 20000, 7);
    constexpr IdParts parts = parse_id64(cl_ord_id);
    assert(parts.acct_id == 0x1234);
    assert(parts.date_days == 20000);
    assert(parts.seq == 7);

    // parent_id 与 ClOrdID 同布局,parse_id64 共用
    constexpr uint64_t parent_id = make_parent_id(0x1234, 20000, 7);
    constexpr IdParts pparts = parse_id64(parent_id);
    assert(pparts.acct_id == 0x1234);
    assert(pparts.date_days == 20000);
    assert(pparts.seq == 7);

    // t0_instance_id: bit63=1,与 parent_id 空间天然隔离
    constexpr uint64_t t0_id = make_t0_instance_id(20000, 5);
    assert(is_t0_instance_id(t0_id));
    assert(!is_t0_instance_id(parent_id));
    assert(!is_t0_instance_id(cl_ord_id));

    // client_order_id: 无 acct 段,高位 [63:48] 恒 0
    constexpr uint64_t coid = make_client_order_id(20000, 42);
    assert((coid >> 48) == 0);
    constexpr IdParts cparts = parse_id64(coid);
    assert(cparts.acct_id == 0);
    assert(cparts.date_days == 20000);
    assert(cparts.seq == 42);

    // epoch ns -> 自 1970-01-01 起天数,UTC 向下取整
    assert(date_days_from_epoch_ns(0) == 0);
    assert(date_days_from_epoch_ns(86'400'000'000'000LL * 3) == 3);

    return 0;
}
