// 行情网关扇出三个线上消息结构回归(Spec §3.3):sizeof 冻结(与头内
// LUMIN_POD_CHECK 的编译期断言互为冗余,防有人删 static_assert 后尺寸悄悄漂移)、
// offsetof 抽查冻结布局的关键位置(含 brief 已裁决的 MdSignal.model_version==60)、
// status_flags 位值逐位冻结、value-init 全零(含 reserved,发送侧约定 Spec §1.3)、
// 聚合初始化 round-trip 抽验字段可正常读写。

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "comm/wire/md_msgs.h"

namespace {

using lumin::wire::MdL1Snapshot;
using lumin::wire::MdSignal;
using lumin::wire::MdSnapshotFlags;
using lumin::wire::MdStatus;
using lumin::wire::PriceLevel;

void check_sizes()
{
    // Spec §3.3 尾注尺寸逐个冻结:16/276/80/36
    assert(sizeof(PriceLevel) == 16);
    assert(sizeof(MdL1Snapshot) == 276);
    assert(sizeof(MdSignal) == 80);
    assert(sizeof(MdStatus) == 36);
}

void check_offsets()
{
    // pack(1) 下字段起点 = 前序字段宽度和,抽查跨对齐边界的关键位置:
    // 漂移(字段错序/多删/类型换宽)会先在这些位置暴露
    assert(offsetof(MdL1Snapshot, bids) == 112);
    assert(offsetof(MdL1Snapshot, asks) == 192);
    assert(offsetof(MdL1Snapshot, status_flags) == 272);
    assert(offsetof(MdSignal, model_version) == 60);
}

void check_flags()
{
    // status_flags 位定义逐位冻结(Spec §3.3):bit0 停牌 bit1 集合竞价
    // bit2 已涨停 bit3 已跌停 bit4 静止(M5 随快照) bit5 源降级
    using F = MdSnapshotFlags;
    assert(static_cast<uint16_t>(F::kSuspended) == (1 << 0));
    assert(static_cast<uint16_t>(F::kAuction) == (1 << 1));
    assert(static_cast<uint16_t>(F::kAtUpperLimit) == (1 << 2));
    assert(static_cast<uint16_t>(F::kAtLowerLimit) == (1 << 3));
    assert(static_cast<uint16_t>(F::kStatic) == (1 << 4));
    assert(static_cast<uint16_t>(F::kSourceDegraded) == (1 << 5));
}

void check_zero_init()
{
    // value-init 必须把含 reserved 在内的全部字节清零(Spec §1.3 发送侧约定:
    // reserved 清零传输,未来划出字段时老帧语义不变)
    MdL1Snapshot snap{};
    const unsigned char zeros[sizeof(snap)] = {0};
    assert(std::memcmp(&snap, zeros, sizeof(snap)) == 0);
}

void check_roundtrip()
{
    // 聚合初始化 + 读回:字段按声明序可正常赋值/读取
    MdL1Snapshot snap{};
    snap.md_seq = 1001;
    snap.last = 17012500000;  // 万分之一
    snap.bids[4].price = 17012000000;
    snap.bids[4].qty = 200;
    snap.asks[0].price = 17013000000;
    snap.asks[0].qty = 300;
    snap.status_flags =
        static_cast<uint16_t>(MdSnapshotFlags::kSuspended) | static_cast<uint16_t>(MdSnapshotFlags::kStatic);
    std::memcpy(snap.symbol, "600519", 7);
    assert(snap.md_seq == 1001);
    assert(snap.last == 17012500000);
    assert(snap.bids[4].price == 17012000000);
    assert(snap.bids[4].qty == 200);
    assert(snap.asks[0].price == 17013000000);
    assert(snap.asks[0].qty == 300);
    assert(snap.status_flags == ((1 << 0) | (1 << 4)));
    assert(std::memcmp(snap.symbol, "600519", 7) == 0);

    MdSignal sig{};
    sig.direction = -1;
    sig.confidence_ppm = 990000;
    sig.score = 1.5f;
    sig.source = 2;  // cross
    std::memcpy(sig.signal_id, "0123456789abcdef", 16);
    std::memcpy(sig.model_version, "v1.2.3-model", 13);
    assert(sig.direction == -1);
    assert(sig.confidence_ppm == 990000);
    assert(sig.score == 1.5f);
    assert(sig.source == 2);
    assert(std::memcmp(sig.signal_id, "0123456789abcdef", 16) == 0);
    assert(std::memcmp(sig.model_version, "v1.2.3-model", 13) == 0);

    MdStatus st{};
    st.status = 3;  // 静止解除
    st.md_seq = 88;
    st.ts_ns = 1730000000000000000ll;
    assert(st.status == 3);
    assert(st.md_seq == 88);
    assert(st.ts_ns == 1730000000000000000ll);
}

}  // namespace

int main()
{
    check_sizes();
    check_offsets();
    check_flags();
    check_zero_init();
    check_roundtrip();
    return 0;
}
