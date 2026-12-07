# 断言是测试的全部价值: 压倒 Release 构建注入的 -DNDEBUG, 防止测试静默空壳
add_compile_options(-UNDEBUG)

# 骨架常量回归(锚 §2.4/§2.2): topic/容量/最大帧体冻结 + boot_id 生成口径。
# 测试目标按任务逐个追加注册(Task 2..7 在本文件末尾续写)
add_executable(test_gateway_skeleton test_gateway_skeleton.cc)
target_link_libraries(test_gateway_skeleton PRIVATE lumin::gw lumin::comm)
target_compile_options(test_gateway_skeleton PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_gateway_skeleton COMMAND test_gateway_skeleton)

# Task 2: 帧发布器(建通道/陈旧恢复/推送/心跳/拥塞超时)
add_executable(test_frame_publisher test_frame_publisher.cc)
target_link_libraries(test_frame_publisher PRIVATE lumin::gw lumin::comm)
target_compile_options(test_frame_publisher PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_frame_publisher COMMAND test_frame_publisher)

# Task 3: 帧订阅端(订阅重试/两段式取帧/seq·boot·静默跟踪)
add_executable(test_frame_subscriber test_frame_subscriber.cc)
target_link_libraries(test_frame_subscriber PRIVATE lumin::gw lumin::comm)
target_compile_options(test_frame_subscriber PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_frame_subscriber COMMAND test_frame_subscriber)

# Task 4: trade_gateway App(三通道接线/投影/RESYNC/心跳)
add_executable(test_trade_gw_app test_trade_gw_app.cc)
target_link_libraries(test_trade_gw_app PRIVATE lumin::gw lumin::comm)
target_compile_options(test_trade_gw_app PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_trade_gw_app COMMAND test_trade_gw_app)

# Task 5: query_gateway 副本 + App(RESYNC/boot 重订阅/成交上限)
add_executable(test_replica_query_app test_replica_query_app.cc)
target_link_libraries(test_replica_query_app PRIVATE lumin::gw lumin::comm)
target_compile_options(test_replica_query_app PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_query_gw_app COMMAND test_replica_query_app)

# Task 7: 双进程端到端(引擎→trade_gateway→reports/fanout→query_gateway)
add_executable(test_e2e_dual_gateway test_e2e_dual_gateway.cc)
target_link_libraries(test_e2e_dual_gateway PRIVATE lumin::gw lumin::comm)
target_compile_options(test_e2e_dual_gateway PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_e2e_dual_gateway COMMAND test_e2e_dual_gateway)

# 交易业务内核第一阶段回归: 订单闭环/部分成交撤单/幂等/Redis 恢复/风控闸。
# 测试与通道平面测试同树注册，保证 gateway 一条命令验全。
add_executable(test_trade_core test_trade_core.cc)
target_link_libraries(test_trade_core PRIVATE lumin_trade_core)
target_compile_options(test_trade_core PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_trade_core COMMAND test_trade_core)

add_executable(test_account_manager test_account_manager.cc)
target_link_libraries(test_account_manager PRIVATE lumin_trade_core)
target_compile_options(test_account_manager PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_account_manager COMMAND test_account_manager)

# 算法拆单子单桥接:引擎 ChildOrder/ChildCancel → GatewayCore → reports/fanout。
add_executable(test_child_order_bridge test_child_order_bridge.cc)
target_link_libraries(test_child_order_bridge PRIVATE lumin::gw lumin::comm lumin_trade_core)
target_compile_options(test_child_order_bridge PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_child_order_bridge COMMAND test_child_order_bridge)

# Reservation request/consume/release accounting and idempotency.
add_executable(test_reservation_ledger test_reservation_ledger.cc)
target_link_libraries(test_reservation_ledger PRIVATE lumin::gw lumin::comm)
target_compile_options(test_reservation_ledger PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_reservation_ledger COMMAND test_reservation_ledger)

add_executable(test_redis_config test_redis_config.cc)
target_link_libraries(test_redis_config PRIVATE lumin::tomlplusplus)
target_compile_options(test_redis_config PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME test_redis_config COMMAND test_redis_config)

if(APPLE)
    # macOS has no /dev/shm mount. byte_channel still uses regular files with
    # MAP_SHARED, so keep CTest self-contained by assigning a writable prefix
    # under this build tree. Launchers may override it at runtime.
    set(LUMIN_GATEWAY_TEST_SHARED_PREFIX "${CMAKE_BINARY_DIR}/shared")
    file(MAKE_DIRECTORY "${LUMIN_GATEWAY_TEST_SHARED_PREFIX}")
    set_tests_properties(
        test_gateway_skeleton
        test_frame_publisher
        test_frame_subscriber
        test_trade_gw_app
        test_query_gw_app
        test_e2e_dual_gateway
        test_trade_core
        test_account_manager
        test_child_order_bridge
        test_reservation_ledger
        test_redis_config
        PROPERTIES ENVIRONMENT
        "LUMIN_SHARED_MEMORY_PREFIX=${LUMIN_GATEWAY_TEST_SHARED_PREFIX}")
endif()
