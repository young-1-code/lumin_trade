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
