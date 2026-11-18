#include "lumin/t0_strategy/process.hpp"
#include "lumin/config/env.hpp"

#include <csignal>
#include <cstring>
#include <iostream>
#include <string>

namespace {
lumin::t0::T0Process* g_process = nullptr;

void handle_signal(int) {
    if (g_process != nullptr) g_process->request_stop();
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "lumin_t0_strategy_process --config FILE\n";
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--self-check") return 0;
    std::string config_file = "config/t0_strategy.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_file = argv[2];
    else if (argc != 1) {
        std::cerr << "usage: lumin_t0_strategy_process --config FILE\n";
        return 2;
    }
    std::string error;
    auto document = lumin::config::load_document(config_file, &error);
    if (!document) {
        std::cerr << "invalid T0 config " << config_file << ": " << error << '\n';
        return 2;
    }
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        std::cerr << "T0 strategy mode must be shared\n";
        return 2;
    }
    // 生产启动时在此注入 byte_channel 适配器；策略核心不直接依赖传输实现。
    lumin::t0::T0Process process;
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    return process.run();
}
