# 断言是测试的全部价值: 压倒 Release 构建注入的 -DNDEBUG, 防止测试静默空壳
add_compile_options(-UNDEBUG)

# 骨架常量回归(锚 §2.4/§2.2): topic/容量/最大帧体冻结 + boot_id 生成口径。
# 测试目标按任务逐个追加注册(Task 2..7 在本文件末尾续写)
add_executable(test_gateway_skeleton test_gateway_skeleton.cc)
target_link_libraries(test_gateway_skeleton PRIVATE lumin::gw lumin::comm)
target_compile_options(test_gateway_skeleton PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_gateway_skeleton COMMAND test_gateway_skeleton)
