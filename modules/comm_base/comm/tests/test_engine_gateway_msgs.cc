// 引擎<->网关 13 个线上消息结构回归(Spec §3.1/§3.2):sizeof 冻结(与头内
// LUMIN_POD_CHECK 的编译期断言互为冗余,防有人删 static_assert 后尺寸悄悄漂移)、
// offsetof 抽查冻结布局的关键位置、value-init 全零(含 reserved,发送侧约定
// Spec §1.3)、聚合初始化 round-trip 抽验字段可正常读写。

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/trade_manager_msgs.h"

namespace {

using lumin::wire::ChildCancelMsg;
using lumin::wire::ChildOrderMsg;
using lumin::wire::CtrlAck;
using lumin::wire::EntityCtrl;
using lumin::wire::ExecutionReport;
using lumin::wire::ParamSlot;
using lumin::wire::ParentStateMsg;
using lumin::wire::ProgressSnapshotMsg;
using lumin::wire::ResvEvent;
using lumin::wire::ResvRequest;
using lumin::wire::ResyncMark;
using lumin::wire::T0EventMsg;
using lumin::wire::TerminalCmd;
using lumin::wire::TradeCancelCommand;
using lumin::wire::TradeEntityCommand;
using lumin::wire::TradeOrderCommand;

void check_sizes()
{
    // Spec §3.1/§3.2 尾注尺寸逐个冻结
    assert(sizeof(ChildOrderMsg) == 96);
    assert(sizeof(ChildCancelMsg) == 24);
    assert(sizeof(CtrlAck) == 24);
    assert(sizeof(ResvRequest) == 52);
    assert(sizeof(ParentStateMsg) == 40);
    assert(sizeof(ProgressSnapshotMsg) == 48);
    assert(sizeof(T0EventMsg) == 84);
    assert(sizeof(ExecutionReport) == 124);
    assert(sizeof(ResvEvent) == 48);
    assert(sizeof(TerminalCmd) == 40);
    assert(sizeof(ResyncMark) == 24);
    assert(sizeof(ParamSlot) == 12);
    assert(sizeof(EntityCtrl) == 200);
    assert(sizeof(TradeOrderCommand) == 112);
    assert(sizeof(TradeCancelCommand) == 56);
    assert(sizeof(TradeEntityCommand) == 224);
}

void check_offsets()
{
    // pack(1) 下字段起点 = 前序字段宽度和,抽查跨对齐边界的关键位置:
    // 漂移(字段错序/多删/类型换宽)会先在这些位置暴露
    assert(offsetof(ChildOrderMsg, symbol) == 32);
    assert(offsetof(ChildOrderMsg, signal_id) == 68);
    assert(offsetof(ExecutionReport, err_code) == 60);
    assert(offsetof(EntityCtrl, params) == 104);
}

void check_zero_init()
{
    // value-init 必须把含 reserved 在内的全部字节清零(Spec §1.3 发送侧约定:
    // reserved 清零传输,未来划出字段时老帧语义不变)
    ChildOrderMsg msg{};
    const unsigned char zeros[sizeof(msg)] = {0};
    assert(std::memcmp(&msg, zeros, sizeof(msg)) == 0);
}

void check_roundtrip()
{
    // 聚合初始化 + 读回:字段按声明序可正常赋值/读取
    ChildOrderMsg msg{};
    msg.parent_id = 0x1122334455667788ull;
    msg.side = static_cast<uint8_t>(lumin::wire::Side::kSell);
    msg.price = 123450000;  // 万分之一
    msg.signal_ts_ns = 1730000000000000000ll;
    std::memcpy(msg.symbol, "600519.SH", 10);
    assert(msg.parent_id == 0x1122334455667788ull);
    assert(msg.side == 2);
    assert(msg.price == 123450000);
    assert(msg.signal_ts_ns == 1730000000000000000ll);
    assert(std::memcmp(msg.symbol, "600519.SH", 10) == 0);

    // 枚举值冻结(Spec §3.1/§3.2):k 前缀命名,数值逐个照抄
    assert(static_cast<uint8_t>(lumin::wire::Side::kBuy) == 1);
    assert(static_cast<uint8_t>(lumin::wire::Side::kSell) == 2);
    assert(static_cast<uint8_t>(lumin::wire::OrdType::kLimit) == 1);
    assert(static_cast<uint8_t>(lumin::wire::OrdType::kMarketBest5RemainLimit) == 5);
    assert(static_cast<uint8_t>(lumin::wire::Biz::kFuture) == 8);
    assert(static_cast<uint8_t>(lumin::wire::IntentSource::kManual) == 5);
    assert(static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoTwap) == 6);
    assert(static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoPov) == 7);
    assert(static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoVwap) == 8);
    assert(static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoSmart) == 9);
    assert(static_cast<uint8_t>(lumin::wire::RptType::kAck) == 1);
    assert(static_cast<uint8_t>(lumin::wire::RptType::kExpired) == 7);
}

void check_entity_ctrl_tail()
{
    // EntityCtrl 尾部 ParamSlot[8]:定长参数槽整体在结构内,末槽起点 = 104+7*12
    EntityCtrl ctrl{};
    ctrl.ctrl_id = 7;
    ctrl.params[7].key = 3;
    ctrl.params[7].value = 42;
    assert(offsetof(EntityCtrl, params) + sizeof(ParamSlot) * 8 == sizeof(EntityCtrl));
    assert(ctrl.params[7].key == 3);
    assert(ctrl.params[7].value == 42);
    assert(ctrl.ctrl_id == 7);
}

}  // namespace

int main()
{
    check_sizes();
    check_offsets();
    check_zero_init();
    check_roundtrip();
    check_entity_ctrl_tail();
    return 0;
}
