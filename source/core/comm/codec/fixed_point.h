// 定点换算(Spec §1.3):价格/金额走万分之一,比例/置信度走 ppm。
// 为什么定点:驱动决策的字段一律定点,回测与实盘口径可比,杜绝
// double 在语言/平台间的尾数漂移。本头只做编码换算,不做值域饱和 ——
// 值域校验是网关入口职责(Spec §5.1),这里再夹一层会导致两侧各判
// 各的、同一笔单结论相反。

#pragma once

#include <cmath>
#include <cstdint>

namespace lumin::codec {

// 万分之一:覆盖 A股 0.01 元与期货最小 tick(如 0.005)(Spec §1.3)
inline constexpr int64_t kPriceScale = 10'000;
// ppm(百万分之一):比例/置信度统一单位,0.6 -> 600000
inline constexpr int64_t kPpmScale = 1'000'000;

// 元 -> 万分之一。std::llround 半值远离零(0.5 进位到 1),与
// lumin_codec.py 的 half-away-from-zero 实现位级对齐(对拍契约)。
inline int64_t price_to_fixed(double price)
{
    return std::llround(price * static_cast<double>(kPriceScale));
}

// 万分之一 -> 元。仅用于展示/日志,禁止结果再回写线上字段
inline double fixed_to_price(int64_t fixed)
{
    return static_cast<double>(fixed) / static_cast<double>(kPriceScale);
}

// 比例([0,1] 或其他无量纲比) -> ppm,舍入口径同上
inline int64_t ratio_to_ppm(double ratio)
{
    return std::llround(ratio * static_cast<double>(kPpmScale));
}

// ppm -> 比例,仅展示侧使用
inline double ppm_to_ratio(int64_t ppm)
{
    return static_cast<double>(ppm) / static_cast<double>(kPpmScale);
}

}  // namespace lumin::codec
