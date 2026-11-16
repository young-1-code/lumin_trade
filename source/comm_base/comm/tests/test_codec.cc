// codec 契约回归(Spec §1.3/§4.3):定点换算 / 标的代码 / 信号 ID hex / 传输时间戳。
// 本文件同时是对拍样例的 C++ 侧输出端:--dump 按 key=value 打印固定样例编码,
// 与 codec/lumin_codec.py --dump 逐行对拍 —— 跨语言位级一致是契约的硬要求,
// 两侧样例值与键名必须同源同步改动,禁止只改一边。
//
// 样例刻意只用整数值/hex/0-1 布尔作 value:浮点反解(fixed_to_price)的文本化
// 在 C++(printf)与 Python(repr)之间没有免维护的位级格式协议,对拍无增益,
// 解码正确性由本测试内的数值断言覆盖。

#include <cassert>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "comm/codec/fixed_point.h"
#include "comm/codec/signal_id.h"
#include "comm/codec/symbol.h"
#include "comm/codec/time.h"

namespace {

// 与 lumin_codec.py 同源的 32 字符样例:30 个 '0' + "ff"(末字节 0xff,
// 其余 15 字节全 0)。注意:brief 中写作 "00"*31+"ff" 是笔误 —— 那是 64 个
// hex 字符,signal_id_from_hex 按契约只接受严格 32 字符,此处取 32 字符形态。
constexpr char kSampleIdLower[] = "000000000000000000000000000000ff";
// 大小写混合输入:验证解码端大小写均可,输出统一小写
constexpr char kSampleIdMixed[] = "0123456789ABCDEFFEDCBA9876543210";
// 32 字符但含非 hex 字符(31 个 '0' + 'g',brief Step 1 用例)
constexpr char kSampleIdBadChar[] = "000000000000000000000000000000g";
// 31 字符:长度不足
constexpr char kSampleIdBadLen[] = "0000000000000000000000000000000";

// 对拍样例统一在此打印:key 与 value 均为 ASCII 定宽文本,两侧逐字符相等
void dump_samples()
{
    char sym[16];
    uint8_t id[16];
    char hex[33];

    std::printf("price_12_3456=%" PRId64 "\n", lumin::codec::price_to_fixed(12.3456));
    std::printf("price_0_01=%" PRId64 "\n", lumin::codec::price_to_fixed(0.01));
    std::printf("ppm_0_6=%" PRId64 "\n", lumin::codec::ratio_to_ppm(0.6));
    std::printf("ppm_1_0=%" PRId64 "\n", lumin::codec::ratio_to_ppm(1.0));

    std::printf("symbol_ok_600519=%d\n", lumin::codec::symbol_set(sym, "600519") ? 1 : 0);
    std::printf("symbol_ok_IF2612=%d\n", lumin::codec::symbol_set(sym, "IF2612") ? 1 : 0);
    std::printf("symbol_bad_empty=%d\n", lumin::codec::symbol_set(sym, "") ? 1 : 0);
    // 16 字符:超 15 上限(该串恰为 16 个可打印字符,长度是唯一非法点)
    std::printf("symbol_bad_len16=%d\n", lumin::codec::symbol_set(sym, "0123456789ABCDEF") ? 1 : 0);
    std::printf("symbol_bad_space=%d\n", lumin::codec::symbol_set(sym, "60 519") ? 1 : 0);
    // UTF-8 中文每字节 >= 0x80,超出可打印 ASCII 值域
    std::printf("symbol_bad_utf8=%d\n", lumin::codec::symbol_set(sym, "茅台600") ? 1 : 0);

    // 信号 ID 往返:from_hex(大小写均可) -> to_hex(统一小写)。
    // 用 assert 而非 if:样例若被改坏,对拍子进程直接非零退出,差异更醒目
    assert(lumin::codec::signal_id_from_hex(kSampleIdLower, id));
    lumin::codec::signal_id_to_hex(id, hex);
    std::printf("signal_id_roundtrip_lower=%s\n", hex);

    assert(lumin::codec::signal_id_from_hex(kSampleIdMixed, id));
    lumin::codec::signal_id_to_hex(id, hex);
    std::printf("signal_id_roundtrip_mixed=%s\n", hex);
    std::printf("signal_id_bad_char=%d\n", lumin::codec::signal_id_from_hex(kSampleIdBadChar, id) ? 1 : 0);
    std::printf("signal_id_bad_len=%d\n", lumin::codec::signal_id_from_hex(kSampleIdBadLen, id) ? 1 : 0);
}

// 断言 dst 全字节等于哨兵值(验证失败路径整体不动,不写半截数据)
void expect_untouched(const unsigned char* p, std::size_t n)
{
    for (std::size_t i = 0; i < n; ++i) {
        assert(p[i] == 0xAA);
    }
}

void run_tests()
{
    using lumin::codec::fixed_to_price;
    using lumin::codec::price_to_fixed;
    using lumin::codec::ratio_to_ppm;

    // --- 定点换算(Spec §1.3):万分之一价格 / ppm 比例,半值远离零(llround),
    // 不做值域饱和 —— 值域校验是网关入口职责(Spec §5.1)。
    assert(price_to_fixed(12.3456) == 123456);
    assert(price_to_fixed(0.01) == 100);
    assert(fixed_to_price(123456) == 12.3456);
    assert(price_to_fixed(-12.3456) == -123456);  // 负价对称(远离零口径)
    assert(ratio_to_ppm(0.6) == 600000);
    assert(ratio_to_ppm(1.0) == 1'000'000);
    assert(lumin::codec::ppm_to_ratio(600000) == 0.6);

    // --- 标的代码(Spec §1.3):ASCII 裸代码,右补 NUL,长 1..15,
    // 每字节 [0x21,0x7E](可打印非空格)。
    char sym[16];
    std::memset(sym, 0xAA, sizeof(sym));
    assert(lumin::codec::symbol_set(sym, "600519"));
    assert(lumin::codec::symbol_view(sym) == "600519");
    assert(sym[15] == '\0');  // memset 清零保证右补 NUL 且尾字节全 0
    for (int i = 6; i < 16; ++i) {
        assert(sym[i] == '\0');
    }
    assert(lumin::codec::symbol_set(sym, "IF2612"));
    assert(lumin::codec::symbol_view(sym) == "IF2612");
    // 15 字符恰在上限,放行
    assert(lumin::codec::symbol_set(sym, "ABCDEFGHIJKLMNO"));
    assert(lumin::codec::symbol_view(sym).size() == 15);

    // 非法输入整体拒绝且 dst 保持原样(哨兵验证不写半截)
    std::memset(sym, 0xAA, sizeof(sym));
    assert(!lumin::codec::symbol_set(sym, ""));  // 空
    expect_untouched(reinterpret_cast<const unsigned char*>(sym), sizeof(sym));

    std::memset(sym, 0xAA, sizeof(sym));
    assert(!lumin::codec::symbol_set(sym, "0123456789ABCDEF"));  // 16 字符
    expect_untouched(reinterpret_cast<const unsigned char*>(sym), sizeof(sym));

    std::memset(sym, 0xAA, sizeof(sym));
    assert(!lumin::codec::symbol_set(sym, "60 519"));  // 含空格(0x20 低于 0x21)
    expect_untouched(reinterpret_cast<const unsigned char*>(sym), sizeof(sym));

    std::memset(sym, 0xAA, sizeof(sym));
    assert(!lumin::codec::symbol_set(sym, "茅台600"));  // 中文:字节越出 ASCII 可打印域
    expect_untouched(reinterpret_cast<const unsigned char*>(sym), sizeof(sym));

    // --- signal_id(Spec §4.3):严格 32 个 hex 字符 <-> 16 字节,非法时 out 不动。
    uint8_t id[16];
    char hex[33];

    std::memset(id, 0xAA, sizeof(id));
    assert(lumin::codec::signal_id_from_hex(kSampleIdLower, id));
    lumin::codec::signal_id_to_hex(id, hex);
    assert(std::string_view(hex) == kSampleIdLower);
    assert(hex[32] == '\0');  // NUL 结尾契约
    assert(id[15] == 0xFF);   // 末字节解出,前 15 字节为 0
    assert(id[0] == 0x00);

    // 大写输入同样接受,输出统一小写
    assert(lumin::codec::signal_id_from_hex(kSampleIdMixed, id));
    lumin::codec::signal_id_to_hex(id, hex);
    assert(std::string_view(hex) == "0123456789abcdeffedcba9876543210");

    // 非法:32 字符含 'g'
    std::memset(id, 0xAA, sizeof(id));
    assert(!lumin::codec::signal_id_from_hex(kSampleIdBadChar, id));
    expect_untouched(id, sizeof(id));
    // 非法:31 字符
    assert(!lumin::codec::signal_id_from_hex(kSampleIdBadLen, id));
    expect_untouched(id, sizeof(id));

    // --- 传输时间戳(Spec §1.3):epoch ns 唯一来源,单调推进。
    const int64_t t1 = lumin::codec::epoch_ns_now();
    const int64_t t2 = lumin::codec::epoch_ns_now();
    assert(t1 > 0);
    assert(t2 >= t1);  // 非递减(时钟粒度内相邻调用可相等): 传输 ts 契约是不回退(get_ns_monotonic 不用于传输)
}

}  // namespace

int main(int argc, char** argv)
{
    // --dump:对拍模式,输出与 lumin_codec.py 完全一致的样例;无参时跑断言
    if (argc > 1 && std::string_view(argv[1]) == "--dump") {
        dump_samples();
        return 0;
    }
    run_tests();
    return 0;
}
