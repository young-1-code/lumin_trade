#include "strategy_engine/runtime/process.hpp"
#include "lumin/config/env.hpp"

#include <csignal>
#include <cstdlib>
#include <fstream>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <unistd.h>

#include <flux/log.hpp>
#include <flux/macros.hpp>

#include "strategy_engine/transport/shared_transport.hpp"
#include "strategy_engine/state/state_store.hpp"
#ifdef LUMIN_STRATEGY_HAS_REDIS
#include "lumin/redis/hiredis_client.hpp"
#include "lumin/redis/redis_cache.hpp"
#endif

namespace {
lumin::strategy::StrategyProcess* g_process = nullptr;

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

void handle_signal(int) {
    if (g_process != nullptr) g_process->request_stop();
}

bool load_runtime_config(const std::string& path, bool& shared, std::string& topic_suffix,
                         bool& memory_state, std::string& env_file,
                         lumin::gw::Timing& timing, std::string& error)
{
    auto document = lumin::config::load_document(path, &error);
    if (!document) return false;
    const std::string mode = lumin::config::string_value(*document, "mode", "shared");
    if (mode != "shared" && mode != "stdin") {
        error = "strategy_engine mode must be shared or stdin";
        return false;
    }
    shared = mode == "shared";
    topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    // Redis is the durable production backend; local smoke configs opt into
    // memory_state explicitly so an omitted option cannot silently lose state.
    memory_state = lumin::config::boolean_value(*document, "memory_state", false);
    env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
    if (const auto* table = lumin::config::table_value(*document, "timing")) {
        timing.heartbeat_ms = lumin::config::integer_value(*table, "heartbeat_ms", timing.heartbeat_ms);
        timing.silence_ms = lumin::config::integer_value(*table, "silence_ms", timing.silence_ms);
        timing.push_timeout_ms = lumin::config::integer_value(*table, "push_timeout_ms", timing.push_timeout_ms);
        timing.retry_ms = lumin::config::integer_value(*table, "retry_ms", timing.retry_ms);
        timing.probe_silence_ms = lumin::config::integer_value(*table, "probe_silence_ms", timing.probe_silence_ms);
    }
    if (!timing.valid()) {
        error = "timing values must be positive";
        return false;
    }
    return true;
}

class StdinTransport final : public lumin::strategy::IProcessTransport {
public:
    bool poll(lumin::strategy::Input& input) override {
        if (closed_) return false;
        auto* buffer = std::cin.rdbuf();
        if (buffer == nullptr) {
            closed_ = true;
            return false;
        }
        if (buffer->in_avail() <= 0) {
            // A pipe can be probed for EOF without blocking. Interactive
            // stdin stays non-blocking so the timer loop keeps running.
            if (!::isatty(STDIN_FILENO)) {
                std::string line;
                if (!std::getline(std::cin, line)) closed_ = true;
                else return parse(line, input);
            }
            return false;
        }
        std::string line;
        if (!std::getline(std::cin, line)) {
            closed_ = true;
            return false;
        }
        return parse(line, input);
    }

    bool closed() const override { return closed_; }

    bool publish(const lumin::strategy::Output& output) override {
        using lumin::strategy::OutputKind;
        switch (output.kind) {
            case OutputKind::ChildOrder:
                std::cout << "order " << output.child_order.parent_id << ' ' << output.child_order.client_order_id << ' '
                          << output.child_order.qty << ' ' << output.child_order.price << '\n';
                break;
            case OutputKind::ChildCancel:
                std::cout << "cancel " << output.child_cancel.parent_id << ' ' << output.child_cancel.client_order_id << ' '
                          << static_cast<unsigned>(output.child_cancel.reason) << '\n';
                break;
            case OutputKind::ParentState:
                std::cout << "state " << output.parent_state.parent_id << ' ' << static_cast<unsigned>(output.parent_state.state)
                          << ' ' << static_cast<unsigned>(output.parent_state.term_reason) << '\n';
                break;
            case OutputKind::Progress:
                std::cout << "progress " << output.progress.parent_id << ' ' << output.progress.filled_qty << ' '
                          << output.progress.target_qty << ' ' << output.progress.progress_ppm << '\n';
                break;
            case OutputKind::CtrlAck:
                std::cout << "ack " << output.ctrl_ack.ctrl_id << ' ' << output.ctrl_ack.entity_id << ' '
                          << static_cast<unsigned>(output.ctrl_ack.accepted) << ' ' << output.ctrl_ack.err_code << '\n';
                break;
            case OutputKind::ReservationRequest:
                std::cout << "reserve " << output.reservation_request.parent_id << ' '
                          << output.reservation_request.request_id << ' '
                          << static_cast<unsigned>(output.reservation_request.kind) << ' '
                          << static_cast<unsigned>(output.reservation_request.op) << ' '
                          << output.reservation_request.qty << ' ' << output.reservation_request.amount << '\n';
                break;
        }
        std::cout.flush();
        return true;
    }

private:
    static bool parse(const std::string& line, lumin::strategy::Input& input) {
        std::istringstream stream(line);
        std::string command;
        stream >> command;
        if (command == "create") {
            uint64_t id = 0;
            uint32_t acct = 0;
            uint32_t prod = 0;
            std::string algo;
            std::string symbol;
            std::string side;
            auto& ctrl = input.entity_control;
            int64_t qty = 0;
            int64_t time_start_ns = 0;
            int64_t time_end_ns = 0;
            if (!(stream >> id >> algo >> acct >> prod >> symbol >> side >> qty >> time_start_ns >> time_end_ns)) return false;
            uint8_t algo_code = 0;
            if (algo == "twap") algo_code = static_cast<uint8_t>(lumin::strategy::AlgoKind::Twap);
            else if (algo == "pov") algo_code = static_cast<uint8_t>(lumin::strategy::AlgoKind::Pov);
            else if (algo == "vwap") algo_code = static_cast<uint8_t>(lumin::strategy::AlgoKind::Vwap);
            else if (algo == "smart") algo_code = static_cast<uint8_t>(lumin::strategy::AlgoKind::Smart);
            else return false;
            uint8_t side_code = 0;
            if (side == "buy") side_code = static_cast<uint8_t>(lumin::wire::Side::kBuy);
            else if (side == "sell") side_code = static_cast<uint8_t>(lumin::wire::Side::kSell);
            else return false;
            ctrl = lumin::wire::EntityCtrl{};
            ctrl.ctrl_id = ++ctrl_seq_;
            ctrl.entity_id = id;
            ctrl.acct_id = acct;
            ctrl.prod_id = prod;
            ctrl.entity = 1;
            ctrl.action = static_cast<uint8_t>(lumin::strategy::Action::Create);
            ctrl.algo = algo_code;
            ctrl.side = side_code;
            ctrl.total_qty = qty;
            ctrl.time_start_ns = time_start_ns;
            ctrl.time_end_ns = time_end_ns;
            std::strncpy(ctrl.symbol, symbol.c_str(), sizeof(ctrl.symbol) - 1);
            // Optional tail: interval_ms max_orders participation_ppm depth_cap_ppm.
            int64_t interval = 30'000;
            int64_t max_orders = 1;
            int64_t participation = 100'000;
            int64_t depth_cap = 300'000;
            stream >> interval >> max_orders >> participation >> depth_cap;
            set_param(ctrl, 1001, interval);
            set_param(ctrl, 1002, max_orders);
            set_param(ctrl, 1201, participation);
            set_param(ctrl, 1202, depth_cap);
            input.kind = lumin::strategy::InputKind::EntityControl;
            return true;
        }
        if (command == "start" || command == "pause" || command == "resume" || command == "stop") {
            uint64_t id = 0;
            if (!(stream >> id)) return false;
            input = lumin::strategy::Input{};
            input.kind = lumin::strategy::InputKind::EntityControl;
            input.entity_control.ctrl_id = ++ctrl_seq_;
            input.entity_control.entity_id = id;
            input.entity_control.action = static_cast<uint8_t>(action(command));
            return true;
        }
        if (command == "market") {
            auto& market = input.market;
            std::string symbol;
            int64_t ts_ns = 0;
            int64_t last = 0;
            int64_t total_volume = 0;
            if (!(stream >> symbol >> ts_ns >> last >> total_volume)) return false;
            market = lumin::wire::MdL1Snapshot{};
            std::strncpy(market.symbol, symbol.c_str(), sizeof(market.symbol) - 1);
            market.ts_ns = ts_ns;
            market.last = last;
            market.total_volume = total_volume;
            for (auto& level : market.bids) stream >> level.qty;
            for (auto& level : market.asks) stream >> level.qty;
            input.kind = lumin::strategy::InputKind::Market;
            return true;
        }
        if (command == "fill") {
            auto& report = input.report;
            uint64_t parent_id = 0;
            uint64_t client_order_id = 0;
            int64_t quantity = 0;
            int64_t price = 0;
            if (!(stream >> parent_id >> client_order_id >> quantity >> price)) return false;
            report = lumin::wire::ExecutionReport{};
            report.parent_id = parent_id;
            report.client_order_id = client_order_id;
            report.qty = quantity;
            report.price = price;
            report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
            input.kind = lumin::strategy::InputKind::ExecutionReport;
            return true;
        }
        return false;
    }

    static lumin::strategy::Action action(const std::string& value) {
        if (value == "pause") return lumin::strategy::Action::Pause;
        if (value == "resume") return lumin::strategy::Action::Resume;
        if (value == "stop") return lumin::strategy::Action::Stop;
        return lumin::strategy::Action::Start;
    }

    static void set_param(lumin::wire::EntityCtrl& ctrl, uint16_t key, int64_t value) {
        for (auto& slot : ctrl.params) {
            if (slot.key == 0) {
                slot.key = key;
                slot.vtype = 1;
                slot.value = value;
                return;
            }
        }
    }

    inline static uint64_t ctrl_seq_ = 0;
    bool closed_{false};
};

int self_check() {
    // The self-check intentionally exercises the same process API used by the
    // stdin transport. A byte_channel adapter can be injected without changing
    // the executor or process logic.
    lumin::strategy::StrategyProcess process;
    lumin::wire::EntityCtrl create{};
    create.ctrl_id = 1;
    create.entity_id = 42;
    create.acct_id = 7;
    create.prod_id = 1;
    create.entity = 1;
    create.action = static_cast<uint8_t>(lumin::strategy::Action::Create);
    create.algo = static_cast<uint8_t>(lumin::strategy::AlgoKind::Twap);
    create.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    create.total_qty = 100;
    create.time_start_ns = 0;
    create.time_end_ns = 60'000'000'000LL;
    std::strncpy(create.symbol, "600519", sizeof(create.symbol) - 1);
    create.params[0] = {1001, 1, 0, 10};
    create.params[1] = {1002, 1, 0, 2};
    lumin::strategy::Input input;
    input.kind = lumin::strategy::InputKind::EntityControl;
    input.entity_control = create;
    if (!process.submit(input)) return 1;
    create.ctrl_id = 2;
    create.action = static_cast<uint8_t>(lumin::strategy::Action::Start);
    input.entity_control = create;
    if (!process.submit(input)) return 2;
    lumin::wire::MdL1Snapshot market{};
    std::strncpy(market.symbol, "600519", sizeof(market.symbol) - 1);
    market.ts_ns = 1;
    market.last = 1'688'0000;
    market.total_volume = 10'000;
    market.asks[0].qty = 1000;
    input = lumin::strategy::Input{};
    input.kind = lumin::strategy::InputKind::Market;
    input.market = market;
    process.submit(input);
    process.run_once(1);
    FLUX_INFO(flux::get("strategy-engine"), "self-check: executors={}", process.executor_count());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--help") {
        std::cout << "lumin-strategy-engine --config FILE\n"
                     "  config mode=shared subscribes reports/market and publishes engine events\n"
                     "stdin commands: create/start/pause/resume/stop/market/fill\n";
        return 0;
    }
    if (argc > 1 && std::string(argv[1]) == "--self-check") {
        init_logging();
        const int result = self_check();
        flux::shutdown();
        return result;
    }

    init_logging();

    std::string config_file = "config/strategy_engine.toml";
    if (argc == 3 && std::string(argv[1]) == "--config") config_file = argv[2];
    else if (argc != 1) {
        FLUX_ERROR(flux::get("strategy-engine"), "only --config FILE is accepted");
        flux::shutdown();
        return 2;
    }
    bool shared = false;
    std::string topic_suffix;
    bool memory_state = false;
    std::string env_file;
    lumin::gw::Timing timing;
    std::string config_error;
    if (!load_runtime_config(config_file, shared, topic_suffix, memory_state, env_file, timing, config_error)) {
        FLUX_ERROR(flux::get("strategy-engine"), "invalid config {}: {}", config_file, config_error);
        flux::shutdown();
        return 2;
    }

    std::unique_ptr<lumin::strategy::IProcessTransport> transport;
    lumin::strategy::SharedTransport* shared_transport_ptr = nullptr;
    if (shared) {
        auto shared_transport = std::make_unique<lumin::strategy::SharedTransport>(
            lumin::strategy::SharedTransport::Config{topic_suffix, timing});
        std::string error;
        const int result = shared_transport->init(&error);
        if (result != 0) {
            FLUX_ERROR(flux::get("strategy-engine"), "shared transport init failed: {}", error);
            flux::shutdown();
            return 1;
        }
        FLUX_INFO(flux::get("strategy-engine"), "strategy-engine shared transport ready{}",
                  topic_suffix.empty() ? std::string{} : " suffix=" + topic_suffix);
        shared_transport_ptr = shared_transport.get();
        transport = std::move(shared_transport);
    } else {
        transport = std::make_unique<StdinTransport>();
    }

    // Strategy snapshots use the same deployment env.toml as the gateway.
    // When hiredis is not compiled in, the process remains usable with the
    // in-memory store for local smoke tests.
    std::shared_ptr<lumin::strategy::IStrategyStateStore> state_store =
        std::make_shared<lumin::strategy::MemoryStrategyStateStore>();
#ifdef LUMIN_STRATEGY_HAS_REDIS
    std::unique_ptr<lumin::redis::HiredisClient> redis_client;
    std::unique_ptr<lumin::redis::RedisCache> redis_cache;
    const char* env_override = std::getenv("LUMIN_ENV_FILE");
    const std::string redis_env_file = env_override != nullptr && *env_override != '\0'
                                           ? std::string(env_override)
                                           : env_file;
    if (!memory_state) {
        std::ifstream env_probe(redis_env_file);
        if (!env_probe.good()) {
            FLUX_ERROR(flux::get("strategy-engine"), "Redis state requested but env file is unavailable: {}",
                       redis_env_file);
            flux::shutdown();
            return 2;
        }
        const auto env = lumin::config::load_env(redis_env_file);
        if (!env) {
            FLUX_ERROR(flux::get("strategy-engine"), "invalid Redis env config: {}", redis_env_file);
            flux::shutdown();
            return 2;
        }
        lumin::redis::HiredisConfig redis_config;
        redis_config.host = env->redis.host;
        redis_config.port = env->redis.port;
        redis_config.password = env->redis.password;
        redis_config.database = env->redis.database;
        redis_client = std::make_unique<lumin::redis::HiredisClient>(std::move(redis_config));
        if (!redis_client->ping()) {
            FLUX_ERROR(flux::get("strategy-engine"), "Redis connection failed; refusing stateful startup");
            flux::shutdown();
            return 1;
        }
        redis_cache = std::make_unique<lumin::redis::RedisCache>(*redis_client, "lumin:strategy:");
        state_store = std::make_shared<lumin::strategy::RedisStrategyStateStore>(*redis_cache, "snapshot:");
        FLUX_INFO(flux::get("strategy-engine"), "strategy snapshot Redis backend ready at {}:{}",
                  env->redis.host, env->redis.port);
    }
#else
    if (!memory_state) {
        FLUX_ERROR(flux::get("strategy-engine"), "strategy Redis state requested but hiredis is unavailable");
        flux::shutdown();
        return 2;
    }
    FLUX_INFO(flux::get("strategy-engine"), "using memory strategy snapshots");
#endif

    lumin::strategy::StrategyProcess process(std::move(transport), std::move(state_store));
    if (process.durable_failure()) {
        FLUX_ERROR(flux::get("strategy-engine"), "strategy snapshot recovery failed; refusing requests");
        flux::shutdown();
        return 1;
    }
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const int result = process.run();
    if (shared_transport_ptr != nullptr && !shared_transport_ptr->error().empty()) {
        FLUX_ERROR(flux::get("strategy-engine"), "shared transport stopped: {}", shared_transport_ptr->error());
    }
    flux::shutdown();
    return result;
}
