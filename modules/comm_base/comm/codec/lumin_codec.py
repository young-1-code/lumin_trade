#!/usr/bin/env python3
"""lumin codec 的 Python 侧对应实现(Spec §1.3/§4.3 跨语言契约)。

与 C++ 侧 modules/comm_base/comm/codec/*.h 位级一致,是对拍
(tests/codec_parity.py)的 Python 端。AI 服务只依赖本文件与
aisignal.proto,不引入 C++ 模块。

--dump 按 key=value 打印固定样例编码,输出必须与
test_codec --dump 逐字符一致 —— 键名与样例两侧同步改动,禁止只改一边。
仅标准库,无第三方依赖。
"""

import math
import sys

# 万分之一与 ppm(Spec §1.3):与 C++ 侧 kPriceScale/kPpmScale 同源
k_price_scale = 10_000
k_ppm_scale = 1_000_000

# 与 tests/test_codec.cc 同源的样例(见该文件注释):
# brief 中 "00"*31+"ff" 为笔误(64 字符),契约只接受严格 32 字符,此处取 32 字符形态
_sample_id_lower = "0" * 30 + "ff"
_sample_id_mixed = "0123456789ABCDEFFEDCBA9876543210"
_sample_id_bad_char = "0" * 31 + "g"
_sample_id_bad_len = "0" * 31


def _round_half_away_from_zero(x):
    # 为什么不用内置 round():Python 3 的 round 是银行家舍入(0.5 -> 0、
    # 2.5 -> 2),而 C++ std::llround 是半值远离零(0.5 -> 1、2.5 -> 3);
    # 对拍要求两侧舍入口径位级一致,故自实现:非负 floor(x+0.5),负数
    # ceil(x-0.5),与 llround 语义相同。
    if x >= 0:
        return math.floor(x + 0.5)
    return math.ceil(x - 0.5)


def price_to_fixed(price):
    """元 -> 万分之一定点(int64 口径的 Python int)。"""
    return _round_half_away_from_zero(price * k_price_scale)


def fixed_to_price(fixed):
    """万分之一 -> 元。仅展示侧使用,禁止结果回写线上字段。"""
    return fixed / k_price_scale


def ratio_to_ppm(ratio):
    """比例 -> ppm,舍入口径与 C++ llround 对齐。"""
    return _round_half_away_from_zero(ratio * k_ppm_scale)


def ppm_to_ratio(ppm):
    """ppm -> 比例,仅展示侧使用。"""
    return ppm / k_ppm_scale


def symbol_check(s):
    """标的代码校验:长 1..15 且每字符可打印 ASCII 非空格([0x21,0x7E])。

    与 C++ symbol_set 的校验口径一致;非法输入整体拒绝,不产生部分写入。
    """
    if not 1 <= len(s) <= 15:
        return False
    return all(0x21 <= ord(c) <= 0x7E for c in s)


_hex_digits = frozenset("0123456789abcdefABCDEF")


def signal_id_from_hex(hex32):
    """32 字符 hex -> 16 字节。非法(长度 != 32 / 含非 hex 字符)返回 None。

    不直接用 bytes.fromhex(hex32):它会宽容跳过空格等空白,与 C++ 侧
    严格 32 字符、无空白的口径不一致,故先做显式字符集校验。
    """
    if len(hex32) != 32 or any(c not in _hex_digits for c in hex32):
        return None
    return bytes.fromhex(hex32)


def signal_id_to_hex(id_bytes):
    """16 字节 -> 32 字符小写 hex(bytes.hex() 天然小写)。"""
    return id_bytes.hex()


def _dump():
    """对拍样例输出:key=value 逐行,与 test_codec --dump 完全一致。"""

    # 布尔值统一按「校验是否通过」打 1/0,与 C++ 侧 ? 1 : 0 同口径
    def ok(flag):
        return 1 if flag else 0

    lines = [
        f"price_12_3456={price_to_fixed(12.3456)}",
        f"price_0_01={price_to_fixed(0.01)}",
        f"ppm_0_6={ratio_to_ppm(0.6)}",
        f"ppm_1_0={ratio_to_ppm(1.0)}",
        f"symbol_ok_600519={ok(symbol_check('600519'))}",
        f"symbol_ok_IF2612={ok(symbol_check('IF2612'))}",
        f"symbol_bad_empty={ok(symbol_check(''))}",
        # 16 字符:超 15 上限(该串恰为 16 个可打印字符,长度是唯一非法点)
        f"symbol_bad_len16={ok(symbol_check('0123456789ABCDEF'))}",
        f"symbol_bad_space={ok(symbol_check('60 519'))}",
        # 中文 ord 越出 [0x21,0x7E],与 C++ 侧逐字节判 0x80+ 等价拒绝
        f"symbol_bad_utf8={ok(symbol_check('茅台600'))}",
    ]
    lower = signal_id_from_hex(_sample_id_lower)
    assert lower is not None, "对拍样例被改坏: _sample_id_lower 非法"
    lines.append(f"signal_id_roundtrip_lower={signal_id_to_hex(lower)}")
    mixed = signal_id_from_hex(_sample_id_mixed)
    assert mixed is not None, "对拍样例被改坏: _sample_id_mixed 非法"
    lines.append(f"signal_id_roundtrip_mixed={signal_id_to_hex(mixed)}")
    lines.append(f"signal_id_bad_char={ok(signal_id_from_hex(_sample_id_bad_char) is not None)}")
    lines.append(f"signal_id_bad_len={ok(signal_id_from_hex(_sample_id_bad_len) is not None)}")
    for line in lines:
        print(line)


def main(argv):
    if "--dump" in argv:
        _dump()
        return 0
    # 无参直接运行时给出可用性提示:本模块是对拍/引用组件,不是 CLI 工具
    print("usage: lumin_codec.py --dump   (输出与 test_codec --dump 对拍的样例)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
