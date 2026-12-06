# 断言是测试的全部价值: 压倒 Release 构建注入的 -DNDEBUG, 防止测试静默空壳
add_compile_options(-UNDEBUG)

# 测试目标按任务逐个追加注册(Task 2..7 在本文件末尾续写);本 task 仅 test_pod_check
add_executable(test_pod_check test_pod_check.cc)
target_link_libraries(test_pod_check PRIVATE lumin::comm)
target_compile_options(test_pod_check PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_pod_check COMMAND test_pod_check)

# id_registry 分配表/位布局冻结回归(Spec §2.3/§2.2/§3.4/§4.2/§8 数值)
add_executable(test_id_registry test_id_registry.cc)
target_link_libraries(test_id_registry PRIVATE lumin::comm)
target_compile_options(test_id_registry PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_id_registry COMMAND test_id_registry)

# Snowflake 母单/子单 ID：同 worker 不重复、跨 worker 隔离、最高位保持 0
add_executable(test_snowflake_id test_snowflake_id.cc)
target_link_libraries(test_snowflake_id PRIVATE lumin::comm)
target_compile_options(test_snowflake_id PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_snowflake_id COMMAND test_snowflake_id)

# codec 契约回归(Spec §1.3/§4.3):定点换算/标的代码/信号 ID hex/传输时间戳
add_executable(test_codec test_codec.cc)
target_link_libraries(test_codec PRIVATE lumin::comm)
target_compile_options(test_codec PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_codec COMMAND test_codec)

# 统一帧头契约回归(Spec §2.2):40B 编解码往返 / CRC32 标准向量 /
# 校验顺序 / seq 空洞 / 心跳体 16B
add_executable(test_frame test_frame.cc)
target_link_libraries(test_frame PRIVATE lumin::comm)
target_compile_options(test_frame PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_frame COMMAND test_frame)

# C++/Python 对拍:两侧 --dump 逐行一致(Spec §9 评审门)。找不到
# Python3 解释器时跳过注册并告警 —— 对拍是加分验收,配置必须总能成功
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME codec_parity
             COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/codec_parity.py
                     $<TARGET_FILE:test_codec> ${CMAKE_CURRENT_SOURCE_DIR}/../codec/lumin_codec.py)
else()
    message(WARNING "Python3 解释器未找到,跳过 codec_parity 对拍注册")
endif()

# 引擎<->网关线上消息结构回归(Spec §3.1/§3.2):13 结构尺寸冻结 /
# 关键字段 offsetof / value-init 全零 / 聚合初始化 round-trip
add_executable(test_engine_gateway_msgs test_engine_gateway_msgs.cc)
target_link_libraries(test_engine_gateway_msgs PRIVATE lumin::comm)
target_compile_options(test_engine_gateway_msgs PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_engine_gateway_msgs COMMAND test_engine_gateway_msgs)

# 行情线上消息结构回归(Spec §3.3):PriceLevel/L1 快照/信号/通道状态四结构
# 尺寸冻结 / 关键字段 offsetof / status_flags 位值 / value-init 全零
add_executable(test_md_msgs test_md_msgs.cc)
target_link_libraries(test_md_msgs PRIVATE lumin::comm)
target_compile_options(test_md_msgs PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_md_msgs COMMAND test_md_msgs)

# byte_channel 进程内往返集成(Spec §2.2/§9 测试要点 1):帧协议建在 SPSC
# 字节流通道之上的可执行证明 —— 连发 3 帧(心跳/子单/L1 快照)后逐帧取回
# 解码,体 memcmp 全等、msg_type/seq 正确、seq_gap 连续。byte_channel 是
# 只读依赖(独立仓库),include 路径从 tests/ 上溯三级到工作区 base 模块
# (tests→comm→core→source):ipc/ 提供 spsc_channel.hpp,上一级 core/ 是
# 其内部 #include "channel_comm.h" 的解析根。不进 lumin_comm 本体 —— 契约
# 头保持自包含,只有集成测试感知传输层。
add_executable(test_channel_roundtrip test_channel_roundtrip.cc)
target_link_libraries(test_channel_roundtrip PRIVATE lumin::comm)
target_include_directories(test_channel_roundtrip PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../comm_base/byte_channel/core/ipc
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../comm_base/byte_channel/core)
target_compile_options(test_channel_roundtrip PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_channel_roundtrip COMMAND test_channel_roundtrip)
