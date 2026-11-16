#include "lumin/t0_strategy/process.hpp"

#include <csignal>

namespace {
lumin::t0::T0Process* g_process = nullptr;

void handle_signal(int) {
    if (g_process != nullptr) g_process->request_stop();
}
}  // namespace

int main() {
    // 生产启动时在此注入 byte_channel 适配器；策略核心不直接依赖传输实现。
    lumin::t0::T0Process process;
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    return process.run();
}
