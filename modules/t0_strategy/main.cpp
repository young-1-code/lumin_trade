#include "t0_strategy/runtime/process.hpp"
#include "t0_strategy/transport/shared_transport.hpp"
#include "lumin/config/env.hpp"
#ifdef LUMIN_T0_HAS_REDIS
#include "lumin/redis/hiredis_client.hpp"
#endif

#include <flux/log.hpp>
#include <flux/macros.hpp>

#include <csignal>
#include <cstring>
#include <cstdio>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {
lumin::t0::T0Process* g_process = nullptr;

void init_logging()
{
    flux::Config config;
    config.sinks = {flux::make_stdout_sink(stderr)};
    flux::init(std::move(config));
}

void handle_signal(int) {
    if (g_process != nullptr) g_process->request_stop();
}

// A small in-process transport keeps --self-check independent from Shared
// memory and external services.  It exercises the same T0Process event loop
// used by the standalone process, including WAL append/replay and outbound
// wire messages.
class SelfCheckTransport final : public lumin::t0::IProcessTransport {
public:
    bool poll(lumin::t0::Event& event) override {
        if (events.empty()) return false;
        event = events.front();
        events.erase(events.begin());
        return true;
    }

    bool publish(const lumin::wire::ChildOrderMsg& order) override {
        orders.push_back(order);
        return true;
    }

    bool publish_ack(const lumin::wire::CtrlAck& ack) override {
        acks.push_back(ack);
        return true;
    }

    bool publish_reservation(const lumin::wire::ResvRequest& request) override {
        reservations.push_back(request);
        return true;
    }

    bool publish_t0_event(const lumin::wire::T0EventMsg& event) override {
        t0_events.push_back(event);
        return true;
    }

    std::vector<lumin::t0::Event> events;
    std::vector<lumin::wire::ChildOrderMsg> orders;
    std::vector<lumin::wire::CtrlAck> acks;
    std::vector<lumin::wire::ResvRequest> reservations;
    std::vector<lumin::wire::T0EventMsg> t0_events;
};

lumin::t0::Event control_event(uint64_t instance_id, uint64_t ctrl_id,
                               uint8_t action, int64_t now_ns) {
    lumin::t0::Event event;
    event.t0_instance_id = instance_id;
    event.type = lumin::t0::EventType::EntityControl;
    event.now_ns = now_ns;
    event.control.ctrl_id = ctrl_id;
    event.control.entity_id = instance_id;
    event.control.entity = 2;
    event.control.action = action;
    event.control.acct_id = 1;
    event.control.prod_id = 1;
    event.control.price_lo = 100'000;
    event.control.total_qty = 300;
    std::strncpy(event.control.symbol, "000001", sizeof(event.control.symbol) - 1);
    event.control.params[0] = {2001, 1, 0, 10'000};
    event.control.params[1] = {2002, 1, 0, 10'000};
    event.control.params[2] = {2003, 1, 0, 100};
    event.control.params[3] = {2004, 1, 0, 300};
    event.control.params[4] = {2005, 1, 0, 3};
    event.control.params[5] = {2008, 1, 0, 20'000};
    return event;
}

int self_check() {
    const uint64_t instance_id = 0x8000000100000001ULL;
    const std::string wal_path = "/tmp/lumin_t0_strategy_self_check-" +
                                 std::to_string(static_cast<unsigned long long>(::getpid())) + ".wal";
    std::remove(wal_path.c_str());

    auto transport = std::make_unique<SelfCheckTransport>();
    auto* transport_ptr = transport.get();
    transport_ptr->events.push_back(control_event(instance_id, 100, 1, 1));
    transport_ptr->events.push_back(control_event(instance_id, 101, 2, 2));

    lumin::t0::T0Process process(std::move(transport));
    std::string error;
    if (!process.configure_wal(wal_path, false, &error) || process.run_once(2) != 0) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check control loop failed: {}", error);
        std::remove(wal_path.c_str());
        return 1;
    }
    auto* instance = process.runtime().find(instance_id);
    if (instance == nullptr || instance->lifecycle() != lumin::t0::LifecycleState::Loaded ||
        transport_ptr->reservations.size() != 1 || transport_ptr->acks.size() < 2) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check create/start did not reach pending reservation");
        std::remove(wal_path.c_str());
        return 2;
    }

    lumin::t0::Event reservation;
    reservation.t0_instance_id = instance_id;
    reservation.type = lumin::t0::EventType::ReservationEvent;
    reservation.now_ns = 3;
    reservation.reservation.parent_id = instance_id;
    reservation.reservation.request_id = 101;
    reservation.reservation.err_code = 0;
    transport_ptr->events.push_back(reservation);
    if (process.run_once(3) != 1 || instance->lifecycle() != lumin::t0::LifecycleState::Running) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check reservation acceptance failed");
        std::remove(wal_path.c_str());
        return 3;
    }

    lumin::t0::Event signal;
    signal.t0_instance_id = instance_id;
    signal.type = lumin::t0::EventType::Signal;
    signal.now_ns = 4;
    signal.signal.symbol = "000001";
    signal.signal.ts_ns = 4;
    signal.signal.direction = -1;
    signal.signal.confidence_ppm = 800'000;
    signal.signal.signal_id[0] = 7;
    lumin::t0::Event market;
    market.t0_instance_id = instance_id;
    market.type = lumin::t0::EventType::Market;
    market.now_ns = 4;
    market.market.symbol = "000001";
    market.market.md_seq = 1;
    market.market.ts_ns = 4;
    market.market.recv_ts_ns = 4;
    market.market.last_e4 = 99'000;
    transport_ptr->events.push_back(signal);
    transport_ptr->events.push_back(market);
    if (process.run_once(4) != 2 || transport_ptr->orders.size() != 1 ||
        transport_ptr->t0_events.empty() || transport_ptr->t0_events.front().evt != 2) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check signal/market did not produce a child order");
        std::remove(wal_path.c_str());
        return 4;
    }

    lumin::t0::Event fill;
    fill.t0_instance_id = instance_id;
    fill.type = lumin::t0::EventType::ExecutionReport;
    fill.now_ns = 5;
    fill.report.parent_id = instance_id;
    fill.report.client_order_id = transport_ptr->orders.front().client_order_id;
    fill.report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    fill.report.filled_qty = transport_ptr->orders.front().qty;
    transport_ptr->events.push_back(fill);
    if (process.run_once(5) != 1 || transport_ptr->t0_events.size() < 2 ||
        transport_ptr->t0_events.back().evt != 3 || transport_ptr->t0_events.back().deviation_qty == 0) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check fill/exposure event failed");
        std::remove(wal_path.c_str());
        return 5;
    }

    lumin::t0::T0Process recovered;
    if (!recovered.configure_wal(wal_path, true, &error) ||
        recovered.runtime().find(instance_id) == nullptr ||
        recovered.runtime().find(instance_id)->lifecycle() != lumin::t0::LifecycleState::Running) {
        FLUX_ERROR(flux::get("t0-strategy"), "self-check WAL recovery failed: {}", error);
        std::remove(wal_path.c_str());
        return 6;
    }
    std::remove(wal_path.c_str());
    FLUX_INFO(flux::get("t0-strategy"), "self-check ok: orders={} events={}",
              transport_ptr->orders.size(), transport_ptr->t0_events.size());
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "lumin_t0_strategy_process --config FILE\n";
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--self-check") {
        init_logging();
        const int result = self_check();
        flux::shutdown();
        return result;
    }
    init_logging();
    std::string config_file = "config/t0_strategy.toml";
    if (argc == 3 && std::strcmp(argv[1], "--config") == 0) config_file = argv[2];
    else if (argc != 1) {
        FLUX_ERROR(flux::get("t0-strategy"), "only --config FILE is accepted");
        flux::shutdown();
        return 2;
    }
    std::string error;
    auto document = lumin::config::load_document(config_file, &error);
    if (!document) {
        FLUX_ERROR(flux::get("t0-strategy"), "invalid config {}: {}", config_file, error);
        flux::shutdown();
        return 2;
    }
    if (lumin::config::string_value(*document, "mode", "shared") != "shared") {
        FLUX_ERROR(flux::get("t0-strategy"), "only shared mode is supported");
        flux::shutdown();
        return 2;
    }
    lumin::t0::SharedTransport::Config transport_config;
    transport_config.topic_suffix = lumin::config::string_value(*document, "topic_suffix");
    if (const auto* timing = lumin::config::table_value(*document, "timing")) {
        transport_config.timing.heartbeat_ms = lumin::config::integer_value(*timing, "heartbeat_ms", transport_config.timing.heartbeat_ms);
        transport_config.timing.silence_ms = lumin::config::integer_value(*timing, "silence_ms", transport_config.timing.silence_ms);
        transport_config.timing.push_timeout_ms = lumin::config::integer_value(*timing, "push_timeout_ms", transport_config.timing.push_timeout_ms);
        transport_config.timing.retry_ms = lumin::config::integer_value(*timing, "retry_ms", transport_config.timing.retry_ms);
        transport_config.timing.probe_silence_ms = lumin::config::integer_value(*timing, "probe_silence_ms", transport_config.timing.probe_silence_ms);
    }
    if (!transport_config.timing.valid()) {
        FLUX_ERROR(flux::get("t0-strategy"), "invalid timing configuration: values must be positive");
        flux::shutdown();
        return 2;
    }
    auto transport = std::make_unique<lumin::t0::SharedTransport>(transport_config);
    if (transport->init(&error) != 0) {
        FLUX_ERROR(flux::get("t0-strategy"), "shared transport init failed: {}", error);
        flux::shutdown();
        return 1;
    }
    lumin::t0::T0Process process(std::move(transport));
    const bool recover = lumin::config::boolean_value(*document, "recover", true);
    const std::string wal_path = lumin::config::string_value(*document, "wal_path");
    const bool redis_state = lumin::config::boolean_value(*document, "redis_state", false);
    const std::string redis_key = lumin::config::string_value(*document, "redis_key", "t0/wal");
#ifdef LUMIN_T0_HAS_REDIS
    std::unique_ptr<lumin::redis::HiredisClient> redis_client;
    std::unique_ptr<lumin::redis::RedisCache> redis_cache;
    std::unique_ptr<lumin::t0::RedisJournal> redis_journal;
#endif
    if (redis_state) {
#ifdef LUMIN_T0_HAS_REDIS
        const std::string env_file = lumin::config::string_value(*document, "env_file", "config/env.toml");
        const auto env = lumin::config::load_env(env_file);
        if (!env) {
            FLUX_ERROR(flux::get("t0-strategy"), "cannot load Redis environment {}", env_file);
            flux::shutdown();
            return 2;
        }
        lumin::redis::HiredisConfig redis_config;
        redis_config.host = env->redis.host;
        redis_config.port = env->redis.port;
        redis_config.password = env->redis.password;
        redis_config.database = env->redis.database;
        redis_client = std::make_unique<lumin::redis::HiredisClient>(redis_config);
        if (!redis_client->ping()) {
            FLUX_ERROR(flux::get("t0-strategy"), "Redis state probe failed; refusing startup");
            flux::shutdown();
            return 1;
        }
        redis_cache = std::make_unique<lumin::redis::RedisCache>(*redis_client, "lumin:t0:");
        redis_journal = std::make_unique<lumin::t0::RedisJournal>(*redis_cache, redis_key);
        if (!process.configure_redis(redis_journal.get(), recover, &error)) {
            FLUX_ERROR(flux::get("t0-strategy"), "Redis WAL recovery failed: {}", error);
            flux::shutdown();
            return 1;
        }
#else
        FLUX_ERROR(flux::get("t0-strategy"), "redis_state=true but this build has no hiredis support");
        flux::shutdown();
        return 2;
#endif
    } else if (!wal_path.empty() && !process.configure_wal(wal_path, recover, &error)) {
        FLUX_ERROR(flux::get("t0-strategy"), "WAL recovery failed: {}", error);
        flux::shutdown();
        return 1;
    }
    g_process = &process;
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    const int result = process.run();
    if (result != 0) FLUX_ERROR(flux::get("t0-strategy"), "process stopped with error {}", result);
    flux::shutdown();
    return result;
}
