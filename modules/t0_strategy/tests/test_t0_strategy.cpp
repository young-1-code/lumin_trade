#include "t0_strategy/strategy/t0_instance.hpp"
#include "t0_strategy/runtime/runtime.hpp"
#include "t0_strategy/runtime/process.hpp"
#include "t0_strategy/transport/shared_transport.hpp"

#include <cassert>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <unistd.h>

using lumin::t0::Config;
using lumin::t0::IntentSource;
using lumin::t0::LevelState;
using lumin::t0::Market;
using lumin::t0::Signal;
using lumin::t0::T0Instance;
using lumin::t0::T0Runtime;
using lumin::t0::Event;
using lumin::t0::Journal;
using lumin::t0::T0Process;

class FakeTransport final : public lumin::t0::IProcessTransport {
public:
    std::vector<lumin::t0::Event> events;
    std::vector<lumin::wire::ChildOrderMsg> orders;
    std::vector<lumin::wire::T0EventMsg> t0_events;
    std::vector<lumin::wire::CtrlAck> acks;
    bool fail_publish = false;
    size_t publish_attempts = 0;
    size_t fail_on_publish = 0;

    bool poll(lumin::t0::Event& event) override {
        if (events.empty()) return false;
        event = events.front();
        events.erase(events.begin());
        return true;
    }

    bool publish(const lumin::wire::ChildOrderMsg& order) override {
        ++publish_attempts;
        if (fail_publish || (fail_on_publish != 0 && publish_attempts == fail_on_publish)) return false;
        orders.push_back(order);
        return true;
    }

    bool publish_t0_event(const lumin::wire::T0EventMsg& event) override {
        t0_events.push_back(event);
        return true;
    }

    bool publish_ack(const lumin::wire::CtrlAck& ack) override {
        acks.push_back(ack);
        return true;
    }
};

namespace {
Config config() {
    Config c;
    c.t0_instance_id = 0x8000000100000001ULL;
    c.symbol = "000001";
    c.base_qty = 10'000;
    c.qty_per_level = 100;
    c.max_deviation_qty = 300;
    c.band_levels = 3;
    c.trading_day = 20'000;
    return c;
}

Signal signal(int64_t ts, int direction, uint32_t confidence) {
    Signal s;
    s.symbol = "000001";
    s.ts_ns = ts;
    s.direction = direction;
    s.confidence_ppm = confidence;
    s.signal_id[0] = 7;
    return s;
}

Market market(int64_t ts, int64_t price) {
    Market m;
    m.symbol = "000001";
    m.md_seq = 1;
    m.ts_ns = ts;
    m.recv_ts_ns = ts;
    m.last_e4 = price;
    return m;
}

Event resync_event(bool begin, uint64_t boot_id, uint32_t count = 0) {
    Event event;
    event.type = begin ? lumin::t0::EventType::ResyncBegin : lumin::t0::EventType::ResyncEnd;
    event.resync.boot_id = boot_id;
    event.resync.record_count = count;
    event.resync.ts_ns = 1;
    return event;
}

void test_shared_resync_decoder() {
    const char* previous_prefix = std::getenv("LUMIN_SHARED_MEMORY_PREFIX");
    const bool had_prefix = previous_prefix != nullptr;
    const std::string old_prefix = previous_prefix == nullptr ? "" : previous_prefix;
    char prefix[] = "/tmp/lumin_t0_resync_shared-XXXXXX";
    assert(::mkdtemp(prefix) != nullptr);
    assert(::setenv("LUMIN_SHARED_MEMORY_PREFIX", prefix, 1) == 0);
    const std::string suffix = "--t0-resync-" + std::to_string(::getpid());
    const std::vector<std::string> topics{
        std::string(lumin::gw::kTopicTmT0Cmd) + suffix,
        std::string(lumin::gw::kTopicGwReports) + suffix,
        std::string(lumin::gw::kTopicMdSnapshot) + suffix,
        std::string(lumin::gw::kTopicMdSignal) + suffix,
        std::string(lumin::gw::kTopicT0Evt) + suffix};
    for (const auto& topic : topics) ::unlink(lumin::gw::detail::shared_path_for_topic(topic).c_str());
    {
        lumin::gw::Timing timing;
        lumin::gw::FramePublisher<SpscPublisher, SpscSubscriber> command;
        lumin::gw::FramePublisher<Pulisher, Subscriber> reports;
        lumin::gw::FramePublisher<Pulisher, Subscriber> snapshots;
        lumin::gw::FramePublisher<Pulisher, Subscriber> signals;
        assert(command.create_or_recover(lumin::gw::kCapTmT0Cmd, topics[0], MemoryType::Shared, timing) == 0);
        assert(reports.create_or_recover(lumin::gw::kCapGwReports, topics[1], MemoryType::Shared, timing) == 0);
        assert(snapshots.create_or_recover(lumin::gw::kCapMdSnapshot, topics[2], MemoryType::Shared, timing) == 0);
        assert(signals.create_or_recover(lumin::gw::kCapMdSignal, topics[3], MemoryType::Shared, timing) == 0);
        lumin::t0::SharedTransport transport({suffix, timing});
        std::string error;
        assert(transport.init(&error) == 0);
        const auto begin = resync_event(true, 77);
        assert(reports.push(static_cast<uint16_t>(lumin::comm::MsgType::kResyncBegin),
                            lumin::comm::kSrcGateway, &begin.resync, sizeof(begin.resync)) == 0);
        Event decoded;
        assert(transport.poll(decoded));
        assert(decoded.type == lumin::t0::EventType::ResyncBegin && decoded.resync.boot_id == 77);
        lumin::wire::ExecutionReport ordinary{};
        ordinary.report_seq = 1;
        assert(reports.push(static_cast<uint16_t>(lumin::comm::MsgType::kExecReport),
                            lumin::comm::kSrcGateway, &ordinary, sizeof(ordinary)) == 0);
        assert(transport.poll(decoded));
        assert(decoded.type == lumin::t0::EventType::ExecutionReport && decoded.t0_instance_id == 0);
        const auto end = resync_event(false, 77, 1);
        assert(reports.push(static_cast<uint16_t>(lumin::comm::MsgType::kResyncEnd),
                            lumin::comm::kSrcGateway, &end.resync, sizeof(end.resync)) == 0);
        assert(transport.poll(decoded));
        assert(decoded.type == lumin::t0::EventType::ResyncEnd && decoded.resync.record_count == 1);
        assert(reports.push(static_cast<uint16_t>(lumin::comm::MsgType::kResyncBegin),
                            lumin::comm::kSrcGateway, nullptr, 0) == 0);
        assert(!transport.poll(decoded));
        assert(transport.closed());
    }
    for (const auto& topic : topics) ::unlink(lumin::gw::detail::shared_path_for_topic(topic).c_str());
    if (had_prefix) assert(::setenv("LUMIN_SHARED_MEMORY_PREFIX", old_prefix.c_str(), 1) == 0);
    else assert(::unsetenv("LUMIN_SHARED_MEMORY_PREFIX") == 0);
    assert(::rmdir(prefix) == 0);
}
}

int main() {
    test_shared_resync_decoder();
    T0Instance pending_start(config());
    assert(pending_start.request_start(99, 100'000));
    assert(pending_start.lifecycle() == lumin::t0::LifecycleState::Loaded);
    pending_start.set_reservation_result(99, true, 1);
    assert(pending_start.lifecycle() == lumin::t0::LifecycleState::Running);

    T0Instance instance(config());
    instance.set_reservation_result(1, true);
    assert(instance.start(1, 100'000));
    assert(instance.on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));

    assert(instance.on_signal(signal(1, -1, 800'000)));
    instance.on_market(market(2, 99'000), 2);
    auto intents = instance.decide(2);
    assert(intents.size() == 1);
    assert(intents[0].source == IntentSource::Grid);
    assert(intents[0].side == 1);

    auto wire = instance.to_wire(intents[0]);
    assert(wire.parent_id == config().t0_instance_id);
    assert(wire.client_order_id == intents[0].client_order_id);
    assert(wire.intent_id == 0);
    assert(std::strncmp(wire.symbol, "000001", 6) == 0);

    lumin::wire::ExecutionReport fill{};
    fill.parent_id = config().t0_instance_id;
    fill.client_order_id = intents[0].client_order_id;
    fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    fill.qty = 100;
    fill.filled_qty = 100;
    instance.on_execution_report(fill);
    assert(instance.deviation_qty() == 100);
    assert(instance.level_states()[0] == LevelState::WaitingRecovery);
    assert(instance.pending_qty() == 0);

    instance.on_close_window();
    auto flat = instance.decide(3);
    assert(flat.size() == 1);
    assert(flat[0].source == IntentSource::Flat);
    assert(flat[0].side == 2);

    T0Instance stopping(config());
    stopping.set_reservation_result(4, true);
    assert(stopping.start(1, 100'000));
    assert(stopping.on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    stopping.on_signal(signal(1, -1, 800'000));
    stopping.on_market(market(2, 99'000), 2);
    auto buy = stopping.decide(2);
    assert(buy.size() == 1);
    lumin::wire::ExecutionReport buy_fill{};
    buy_fill.parent_id = config().t0_instance_id;
    buy_fill.client_order_id = buy[0].client_order_id;
    buy_fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    buy_fill.filled_qty = buy[0].quantity;
    stopping.on_execution_report(buy_fill);
    assert(stopping.stop());
    assert(stopping.lifecycle() == lumin::t0::LifecycleState::Running);
    auto closing = stopping.decide(3);
    assert(closing.size() == 1 && closing[0].source == IntentSource::Flat);
    lumin::wire::ExecutionReport sell_fill{};
    sell_fill.parent_id = config().t0_instance_id;
    sell_fill.client_order_id = closing[0].client_order_id;
    sell_fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    sell_fill.filled_qty = closing[0].quantity;
    stopping.on_execution_report(sell_fill);
    assert(stopping.deviation_qty() == 0);
    assert(stopping.lifecycle() == lumin::t0::LifecycleState::Stopped);

    T0Instance panic(config());
    panic.set_reservation_result(5, true);
    assert(panic.start(1, 100'000));
    assert(panic.on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    panic.on_signal(signal(1, -1, 800'000));
    panic.on_market(market(2, 99'000), 2);
    auto panic_buy = panic.decide(2);
    lumin::wire::ExecutionReport panic_fill{};
    panic_fill.parent_id = config().t0_instance_id;
    panic_fill.client_order_id = panic_buy[0].client_order_id;
    panic_fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    panic_fill.filled_qty = panic_buy[0].quantity;
    panic.on_execution_report(panic_fill);
    panic.on_market(market(3, 97'000), 3);
    assert(panic.mode() == lumin::t0::RuntimeMode::Safe);

    T0Instance pausable(config());
    pausable.set_reservation_result(3, true);
    assert(pausable.start(1, 100'000));
    assert(pausable.on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    pausable.on_signal(signal(1, -1, 800'000));
    pausable.on_market(market(1, 99'000), 1);
    auto pending = pausable.decide(1);
    assert(pending.size() == 1);
    assert(pausable.pause());
    assert(pausable.lifecycle() == lumin::t0::LifecycleState::Running);
    auto cancels = pausable.cancel_orders(2);
    assert(cancels.size() == 1);
    lumin::wire::ExecutionReport cancelled{};
    cancelled.parent_id = config().t0_instance_id;
    cancelled.client_order_id = pending[0].client_order_id;
    cancelled.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kCancelled);
    pausable.on_execution_report(cancelled);
    assert(pausable.lifecycle() == lumin::t0::LifecycleState::Paused);

    T0Instance stale(config());
    stale.set_reservation_result(2, true);
    assert(stale.start(1, 100'000));
    assert(stale.on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    stale.on_signal(signal(1, -1, 800'000));
    stale.on_market(market(1, 99'000), 1);
    stale.on_market(market(1, 99'000), 3'000'000'002LL);
    assert(stale.mode() == lumin::t0::RuntimeMode::Safe);
    assert(stale.decide(3'000'000'002LL).empty());

    auto runtime_instance = std::make_unique<T0Instance>(config());
    runtime_instance->set_reservation_result(6, true);
    assert(runtime_instance->start(1, 100'000));
    assert(runtime_instance->on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    T0Runtime runtime;
    assert(runtime.add(std::move(runtime_instance)));
    Event signal_event;
    signal_event.t0_instance_id = config().t0_instance_id;
    signal_event.type = lumin::t0::EventType::Signal;
    signal_event.signal = signal(1, -1, 800'000);
    assert(runtime.submit(std::move(signal_event)));
    Event market_event;
    market_event.t0_instance_id = config().t0_instance_id;
    market_event.type = lumin::t0::EventType::Market;
    market_event.now_ns = 2;
    market_event.market = market(2, 99'000);
    assert(runtime.submit(std::move(market_event)));
    assert(runtime.dispatch_all() == 2);
    assert(runtime.decide_all(2) == 1);
    assert(runtime.drain_orders().size() == 1);

    const char* journal_path = "/tmp/lumin_t0_strategy_test.wal";
    std::remove(journal_path);
    Journal journal(journal_path);
    assert(journal.append(config().t0_instance_id, "RUNNING", 1));
    bool replayed = false;
    assert(journal.replay([&](uint64_t id, const std::string& event, int64_t ts) {
        replayed = id == config().t0_instance_id && event == "RUNNING" && ts == 1;
    }));
    assert(replayed);
    std::remove(journal_path);

    Event persisted_event;
    persisted_event.t0_instance_id = config().t0_instance_id;
    persisted_event.type = lumin::t0::EventType::ExecutionReport;
    persisted_event.now_ns = 42;
    persisted_event.report.parent_id = config().t0_instance_id;
    persisted_event.report.client_order_id = 77;
    persisted_event.report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    persisted_event.report.filled_qty = 100;
    std::string encoded_event;
    assert(lumin::t0::encode_event(persisted_event, encoded_event));
    Event decoded_event;
    assert(lumin::t0::decode_event(encoded_event, decoded_event));
    assert(decoded_event.type == lumin::t0::EventType::ExecutionReport);
    assert(decoded_event.report.parent_id == persisted_event.report.parent_id);
    assert(decoded_event.report.client_order_id == persisted_event.report.client_order_id);
    assert(decoded_event.report.filled_qty == persisted_event.report.filled_qty);
    Event timer_event;
    timer_event.type = lumin::t0::EventType::Timer;
    std::string encoded_timer;
    assert(lumin::t0::encode_event(timer_event, encoded_timer));
    assert(encoded_timer == "v1|T");
    Event decoded_timer;
    assert(lumin::t0::decode_event(encoded_timer, decoded_timer));
    assert(decoded_timer.type == lumin::t0::EventType::Timer);
    const char* corrupt_path = "/tmp/lumin_t0_strategy_corrupt.wal";
    {
        std::ofstream corrupt(corrupt_path);
        corrupt << "1\t42\t" << encoded_event << "\n";
        corrupt << "torn-record";
    }
    Journal corrupt_journal(corrupt_path);
    size_t recovered_records = 0;
    assert(corrupt_journal.replay([&](uint64_t, const std::string&, int64_t) { ++recovered_records; }));
    assert(recovered_records == 1);
    std::remove(corrupt_path);

    auto transport = std::make_unique<FakeTransport>();
    Event process_signal;
    process_signal.t0_instance_id = config().t0_instance_id;
    process_signal.type = lumin::t0::EventType::Signal;
    process_signal.signal = signal(1, -1, 800'000);
    Event process_market;
    process_market.t0_instance_id = config().t0_instance_id;
    process_market.type = lumin::t0::EventType::Market;
    process_market.now_ns = 2;
    process_market.market = market(2, 99'000);
    transport->events.push_back(std::move(process_signal));
    transport->events.push_back(std::move(process_market));
    auto process_instance = std::make_unique<T0Instance>(config());
    process_instance->set_reservation_result(7, true);
    assert(process_instance->start(1, 100'000));
    assert(process_instance->on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    auto* transport_ptr = transport.get();
    T0Process process(std::move(transport));
    assert(process.runtime().add(std::move(process_instance)));
    assert(process.run_once(2) == 2);
    assert(transport_ptr->orders.size() == 1);
    assert(process.published_orders() == 1);
    assert(transport_ptr->t0_events.size() == 1);
    assert(transport_ptr->t0_events[0].evt == 2);
    assert(transport_ptr->t0_events[0].instance_id == config().t0_instance_id);
    assert(transport_ptr->t0_events[0].armed_mask == 0x7U);

    Event process_fill;
    process_fill.t0_instance_id = config().t0_instance_id;
    process_fill.type = lumin::t0::EventType::ExecutionReport;
    process_fill.now_ns = 3;
    process_fill.report.parent_id = config().t0_instance_id;
    process_fill.report.client_order_id = transport_ptr->orders[0].client_order_id;
    process_fill.report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    process_fill.report.filled_qty = transport_ptr->orders[0].qty;
    transport_ptr->events.push_back(process_fill);
    assert(process.run_once(3) == 1);
    assert(transport_ptr->t0_events.size() == 2);
    assert(transport_ptr->t0_events[1].evt == 3);
    assert(transport_ptr->t0_events[1].deviation_qty != 0);

    const char* process_wal = "/tmp/lumin_t0_process_recovery.wal";
    std::remove(process_wal);
    auto control_transport = std::make_unique<FakeTransport>();
    Event create_event;
    create_event.t0_instance_id = config().t0_instance_id;
    create_event.type = lumin::t0::EventType::EntityControl;
    create_event.now_ns = 1;
    create_event.control.ctrl_id = 100;
    create_event.control.entity_id = config().t0_instance_id;
    create_event.control.entity = 2;
    create_event.control.action = 1;
    create_event.control.acct_id = 1;
    create_event.control.prod_id = 1;
    std::strncpy(create_event.control.symbol, "000001", sizeof(create_event.control.symbol));
    create_event.control.price_lo = 100'000;
    create_event.control.total_qty = 300;
    create_event.control.params[0] = {2001, 4, 0, 10'000};
    create_event.control.params[1] = {2002, 2, 0, 10'000};
    create_event.control.params[2] = {2003, 4, 0, 100};
    create_event.control.params[3] = {2004, 4, 0, 300};
    create_event.control.params[4] = {2005, 1, 0, 3};
    create_event.control.params[5] = {2008, 1, 0, 20'000};
    control_transport->events.push_back(create_event);
    Event start_event = create_event;
    start_event.now_ns = 2;
    start_event.control.ctrl_id = 101;
    start_event.control.action = 2;
    control_transport->events.push_back(start_event);
    auto* control_transport_ptr = control_transport.get();
    T0Process persistent_process(std::move(control_transport));
    assert(persistent_process.configure_wal(process_wal, false));
    assert(persistent_process.run_once(1) == 0);
    auto* pending_instance = persistent_process.runtime().find(config().t0_instance_id);
    assert(pending_instance != nullptr);
    assert(pending_instance->lifecycle() == lumin::t0::LifecycleState::Loaded);
    T0Process pending_recovery;
    std::string pending_recovery_error;
    assert(pending_recovery.configure_wal(process_wal, true, &pending_recovery_error));
    auto* pending_recovered_instance = pending_recovery.runtime().find(config().t0_instance_id);
    assert(pending_recovery_error.empty());
    assert(pending_recovered_instance != nullptr);
    assert(pending_recovered_instance->lifecycle() == lumin::t0::LifecycleState::Loaded);
    Event reservation_event;
    reservation_event.t0_instance_id = config().t0_instance_id;
    reservation_event.type = lumin::t0::EventType::ReservationEvent;
    reservation_event.now_ns = 3;
    reservation_event.reservation.parent_id = config().t0_instance_id;
    reservation_event.reservation.request_id = 101;
    reservation_event.reservation.err_code = 0;
    control_transport_ptr->events.push_back(reservation_event);
    assert(persistent_process.run_once(3) == 1);
    assert(pending_instance->lifecycle() == lumin::t0::LifecycleState::Running);
    T0Process recovered_process;
    std::string recovery_error;
    assert(recovered_process.configure_wal(process_wal, true, &recovery_error));
    assert(recovery_error.empty());
    auto* recovered_instance = recovered_process.runtime().find(config().t0_instance_id);
    assert(recovered_instance != nullptr);
    assert(recovered_instance->lifecycle() == lumin::t0::LifecycleState::Running);
    std::remove(process_wal);

    // A full/downstream-failed channel must never make a generated child
    // order disappear. The process requeues the batch and fails closed so a
    // supervisor can restart it after the transport is healthy.
    auto failed_transport = std::make_unique<FakeTransport>();
    Event failed_signal;
    failed_signal.t0_instance_id = config().t0_instance_id;
    failed_signal.type = lumin::t0::EventType::Signal;
    failed_signal.signal = signal(1, -1, 800'000);
    Event failed_market;
    failed_market.t0_instance_id = config().t0_instance_id;
    failed_market.type = lumin::t0::EventType::Market;
    failed_market.now_ns = 2;
    failed_market.market = market(2, 99'000);
    failed_transport->events.push_back(failed_signal);
    failed_transport->events.push_back(failed_market);
    auto second_config = config();
    second_config.t0_instance_id += 1;
    failed_signal.t0_instance_id = second_config.t0_instance_id;
    failed_market.t0_instance_id = second_config.t0_instance_id;
    failed_transport->events.push_back(failed_signal);
    failed_transport->events.push_back(failed_market);
    failed_transport->fail_on_publish = 2;
    auto* failed_transport_ptr = failed_transport.get();
    auto failed_instance = std::make_unique<T0Instance>(config());
    failed_instance->set_reservation_result(8, true);
    assert(failed_instance->start(1, 100'000));
    assert(failed_instance->on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    auto second_instance = std::make_unique<T0Instance>(second_config);
    second_instance->set_reservation_result(9, true);
    assert(second_instance->start(1, 100'000));
    assert(second_instance->on_availability({second_config.t0_instance_id, 10'000, 1, 1, 20'000}));
    T0Process failed_process(std::move(failed_transport));
    assert(failed_process.runtime().add(std::move(failed_instance)));
    assert(failed_process.runtime().add(std::move(second_instance)));
    assert(failed_process.run_once(2) == 8);
    assert(!failed_process.persistence_failed());
    assert(!failed_process.stopping());
    assert(failed_process.pending_orders() == 1);
    failed_transport_ptr->fail_on_publish = 0;
    assert(failed_process.run_once(3) == 0);
    assert(failed_transport_ptr->orders.size() == 2);
    assert(failed_process.pending_orders() == 0);

    // A previously queued child remains withheld across loop iterations
    // until every shared-stream replay record and the matching END arrive.
    auto resync_transport = std::make_unique<FakeTransport>();
    auto* resync_transport_ptr = resync_transport.get();
    resync_transport->events = {failed_signal, failed_market};
    resync_transport->fail_publish = true;
    auto resync_instance = std::make_unique<T0Instance>(config());
    resync_instance->set_reservation_result(8, true);
    assert(resync_instance->start(1, 100'000));
    assert(resync_instance->on_availability({config().t0_instance_id, 10'000, 1, 1, 20'000}));
    T0Process resync_process(std::move(resync_transport));
    assert(resync_process.runtime().add(std::move(resync_instance)));
    assert(resync_process.run_once(2) == 2);
    assert(resync_process.pending_orders() == 1);
    resync_transport_ptr->fail_publish = false;
    resync_transport_ptr->events.push_back(resync_event(true, 91));
    Event replay_ordinary;
    replay_ordinary.type = lumin::t0::EventType::ExecutionReport;
    replay_ordinary.report.report_seq = 2;
    resync_transport_ptr->events.push_back(replay_ordinary);
    assert(resync_process.run_once(3) == 0);
    assert(resync_process.resyncing());
    assert(resync_process.pending_orders() == 1);
    assert(resync_transport_ptr->orders.empty());
    Event blocked_control = create_event;
    blocked_control.control.action = 4;
    resync_transport_ptr->events.push_back(blocked_control);
    assert(resync_process.run_once(3) == 0);
    assert(!resync_transport_ptr->acks.back().accepted && resync_transport_ptr->acks.back().err_code == 51001);
    resync_transport_ptr->events.push_back(resync_event(false, 91, 1));
    assert(resync_process.run_once(4) == 0);
    assert(!resync_process.resyncing());
    assert(resync_process.pending_orders() == 0);
    assert(resync_transport_ptr->orders.size() == 1);

    const std::vector<std::vector<Event>> invalid_replays{
        {resync_event(false, 91)},
        {resync_event(true, 91), resync_event(true, 91)},
        {resync_event(true, 91), resync_event(false, 92)},
        {resync_event(true, 91), resync_event(false, 91, 1)},
        {resync_event(true, 0)}};
    for (const auto& inputs : invalid_replays) {
        auto invalid_transport = std::make_unique<FakeTransport>();
        auto* invalid_transport_ptr = invalid_transport.get();
        invalid_transport->events = inputs;
        T0Process invalid_process(std::move(invalid_transport));
        assert(invalid_process.run_once(3) == 0);
        assert(invalid_process.persistence_failed() && invalid_process.stopping());
        assert(invalid_transport_ptr->orders.empty());
    }

    const std::string resync_wal = "/tmp/lumin_t0_resync-" + std::to_string(::getpid()) + ".wal";
    std::remove(resync_wal.c_str());
    Journal resync_journal(resync_wal);
    std::string encoded_resync;
    assert(lumin::t0::encode_event(resync_event(true, 91), encoded_resync));
    assert(resync_journal.append(0, encoded_resync, 1));
    T0Process incomplete_recovery;
    assert(!incomplete_recovery.configure_wal(resync_wal, true));
    assert(lumin::t0::encode_event(replay_ordinary, encoded_resync));
    assert(resync_journal.append(0, encoded_resync, 2));
    assert(lumin::t0::encode_event(resync_event(false, 91, 1), encoded_resync));
    assert(resync_journal.append(0, encoded_resync, 3));
    T0Process complete_recovery;
    assert(complete_recovery.configure_wal(resync_wal, true));
    assert(!complete_recovery.resyncing());
    std::remove(resync_wal.c_str());

    return 0;
}
