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
