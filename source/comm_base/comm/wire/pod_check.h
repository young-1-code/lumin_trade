#pragma once

// 线上消息结构的前置契约:POD 检查(Spec §1.3「POD 合法性检查」)。
// wire 消息按字节整体搬运,结构必须 trivially copyable + standard layout,
// 且尺寸冻结——成员增删导致的尺寸漂移必须在编译期暴露,不能等运行期对不上账。
//
// 为什么只有三条断言:C++17 无反射,编译期探测不了「成员里藏了指针」
// (指向进程外地址的指针上线即悬空),只能靠 trivially copyable +
// standard layout 两条 trait 间接排除大部分非法形态,指针/语义问题由评审兜底。
// reserved 字段清零是发送侧约定(Spec §1.3),不属本宏职责。
//
// 宏为全局(不进 lumin::wire 命名空间),供全部契约头在结构定义处直接调用。

#include <type_traits>

// 用法:LUMIN_POD_CHECK(结构名, 冻结尺寸);违约时三条 static_assert 各自带类型名报错
#define LUMIN_POD_CHECK(T, SIZE)                                                                        \
    static_assert(std::is_trivially_copyable_v<T>,                                                      \
                  "LUMIN_POD_CHECK: " #T " must be trivially copyable (no vptr / non-trivial member)"); \
    static_assert(std::is_standard_layout_v<T>, "LUMIN_POD_CHECK: " #T " must be standard layout");     \
    static_assert(sizeof(T) == (SIZE), "LUMIN_POD_CHECK: " #T " must be exactly " #SIZE " bytes")
