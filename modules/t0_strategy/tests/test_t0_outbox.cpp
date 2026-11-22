#include "lumin/t0_strategy/process.hpp"

#include <cassert>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <functional>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_set>
#include <unistd.h>

namespace {
using lumin::t0::Event;
using lumin::t0::EventType;
using lumin::t0::T0Process;

constexpr uint64_t kInstance = 0x8001000100000001ULL;

class Transport final : public lumin::t0::IProcessTransport {
public:
    std::vector<Event> events;
    std::vector<lumin::wire::ChildOrderMsg> sent;
    std::vector<lumin::wire::ChildCancelMsg> cancels;
    std::vector<lumin::wire::ResvRequest> releases;
    std::vector<char> output_order;
    bool fail_publish{false};
    bool fail_cancel{false};
    size_t publish_attempts{0};
    size_t fail_on_publish{0};
    std::function<void(const lumin::wire::ChildOrderMsg&)> before_publish;
    std::function<void()> on_t0_event;
    bool poll(Event& event) override {
        if (events.empty()) return false;
        event = events.front();
        events.erase(events.begin());
        return true;
    }
    bool publish(const lumin::wire::ChildOrderMsg& order) override {
        if (before_publish) before_publish(order);
        ++publish_attempts;
        if (fail_publish || (fail_on_publish != 0 && publish_attempts == fail_on_publish)) return false;
        sent.push_back(order);
        output_order.push_back('O');
        return true;
    }
    bool publish_cancel(const lumin::wire::ChildCancelMsg& cancel) override {
        if (fail_cancel) return false;
        cancels.push_back(cancel);
        output_order.push_back('C');
        return true;
    }
    bool publish_reservation(const lumin::wire::ResvRequest& request) override {
        if (request.op == 2) {
            releases.push_back(request);
            output_order.push_back('R');
        }
        return true;
    }
    bool publish_t0_event(const lumin::wire::T0EventMsg&) override {
        if (on_t0_event) on_t0_event();
        return true;
    }
};

Event control(uint64_t instance_id, uint8_t action) {
    Event event;
    event.type = EventType::EntityControl;
    event.t0_instance_id = instance_id;
    event.now_ns = 1;
    event.control.entity_id = instance_id;
    event.control.ctrl_id = instance_id + action;
    event.control.entity = 2;
    event.control.action = action;
    event.control.acct_id = 1;
    event.control.prod_id = 1;
    event.control.price_lo = 100'000;
    event.control.total_qty = 300;
    std::strncpy(event.control.symbol, "000001", sizeof(event.control.symbol) - 1);
    event.control.params[0] = {2001, 4, 0, 10'000};
    event.control.params[1] = {2002, 2, 0, 10'000};
    event.control.params[2] = {2003, 4, 0, 100};
    event.control.params[3] = {2004, 4, 0, 300};
    event.control.params[4] = {2005, 1, 0, 3};
    event.control.params[5] = {2008, 1, 0, 20'000};
    return event;
}

std::vector<Event> startup(uint64_t instance_id = kInstance) {
    Event reservation;
    reservation.type = EventType::ReservationEvent;
    reservation.t0_instance_id = instance_id;
    reservation.now_ns = 2;
    reservation.reservation.parent_id = instance_id;
    reservation.reservation.request_id = instance_id + 2;
    Event availability;
    availability.type = EventType::Availability;
    availability.t0_instance_id = instance_id;
    availability.now_ns = 2;
    availability.availability = {instance_id, 10'000, 1, 1, 20'000};
    return {control(instance_id, 1), control(instance_id, 2), reservation, availability};
}

std::vector<Event> signal_market(int64_t now_ns, int64_t price) {
    Event signal;
    signal.type = EventType::Signal;
    signal.now_ns = now_ns;
    signal.signal.symbol = "000001";
    signal.signal.ts_ns = now_ns;
    signal.signal.direction = -1;
    signal.signal.confidence_ppm = 800'000;
    Event market;
    market.type = EventType::Market;
    market.now_ns = now_ns;
    market.market.symbol = "000001";
    market.market.md_seq = 1;
    market.market.ts_ns = now_ns;
    market.market.recv_ts_ns = now_ns;
    market.market.last_e4 = price;
    return {signal, market};
}

void add_events(Transport& transport, const std::vector<Event>& events) {
    transport.events.insert(transport.events.end(), events.begin(), events.end());
}

Event report(const lumin::wire::ChildOrderMsg& order, lumin::wire::RptType type, int64_t filled = 0) {
    Event event;
    event.type = EventType::ExecutionReport;
    event.t0_instance_id = order.parent_id;
    event.now_ns = 3;
    event.report.parent_id = order.parent_id;
    event.report.client_order_id = order.client_order_id;
    event.report.rpt_type = static_cast<uint8_t>(type);
    event.report.qty = filled;
    event.report.filled_qty = filled;
    return event;
}

std::string wal_path(const char* name) {
    return "/tmp/lumin-t0-outbox-" + std::string(name) + "-" + std::to_string(::getpid()) + ".wal";
}

void assert_decision_is_durable(const std::string& path, const lumin::wire::ChildOrderMsg& order) {
    bool found = false;
    lumin::t0::Journal journal(path);
    assert(journal.replay([&](uint64_t, const std::string& value, int64_t) {
        Event event;
        assert(lumin::t0::decode_event(value, event));
        if (event.type == EventType::ChildDecision && event.order.client_order_id == order.client_order_id) {
            assert(std::memcmp(&event.order, &order, sizeof(order)) == 0);
            found = true;
        }
    }));
    assert(found);
}

void test_unsent_and_sent_unconfirmed_survive_restart(bool fail_publish) {
    const auto path = wal_path(fail_publish ? "unsent" : "unconfirmed");
    std::remove(path.c_str());
    lumin::wire::ChildOrderMsg original{};
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        raw->events = startup();
        add_events(*raw, signal_market(2, 99'000));
        raw->fail_publish = fail_publish;
        raw->before_publish = [&](const auto& order) {
            assert_decision_is_durable(path, order);
            original = order;
        };
        T0Process process(std::move(transport));
        assert(process.configure_wal(path, false));
        assert(process.run_once(2) == 4);
        assert(!process.persistence_failed());
        assert(raw->sent.size() == (fail_publish ? 0U : 1U));
    }
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    T0Process recovered(std::move(transport));
    assert(recovered.configure_wal(path, true));
    assert(recovered.pending_orders() == 1);
    assert(recovered.runtime().find(kInstance)->pending_qty() == original.qty);
    assert(recovered.run_once(3) == 0);
    assert(raw->sent.size() == 1);
    assert(std::memcmp(&raw->sent[0], &original, sizeof(original)) == 0);
    assert(recovered.pending_orders() == 0);
    // A further restart still retries the same id until a gateway report
    // confirms it, even though the first retry reached the transport.
    T0Process restarted_again;
    assert(restarted_again.configure_wal(path, true));
    assert(restarted_again.pending_orders() == 1);
    std::remove(path.c_str());
}

void test_ack_and_fill_restore_pending_state() {
    const auto path = wal_path("fills");
    std::remove(path.c_str());
    lumin::wire::ChildOrderMsg first{};
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        raw->events = startup();
        add_events(*raw, signal_market(2, 99'000));
        T0Process process(std::move(transport));
        assert(process.configure_wal(path, false));
        assert(process.run_once(2) == 4);
        first = raw->sent.at(0);
        raw->events.push_back(report(first, lumin::wire::RptType::kAck));
        assert(process.run_once(3) == 1);
    }
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        T0Process recovered(std::move(transport));
        assert(recovered.configure_wal(path, true));
        assert(recovered.pending_orders() == 0);
        assert(recovered.runtime().find(kInstance)->pending_qty() == first.qty);
        assert(recovered.run_once(3) == 0);
        assert(raw->sent.empty());
        raw->events.push_back(report(first, lumin::wire::RptType::kFill, first.qty));
        assert(recovered.run_once(3) == 1);
        assert(recovered.runtime().find(kInstance)->deviation_qty() == first.qty);
    }
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    T0Process filled(std::move(transport));
    assert(filled.configure_wal(path, true));
    assert(filled.pending_orders() == 0);
    assert(filled.runtime().find(kInstance)->pending_qty() == 0);
    assert(filled.runtime().find(kInstance)->deviation_qty() == first.qty);
    assert(filled.run_once(4) == 0);
    assert(raw->sent.empty());
    // A new signal may create new work, but must never reuse the old id.
    add_events(*raw, signal_market(5, 99'000));
    assert(filled.run_once(5) == 2);
    assert(raw->sent.size() == 1 && raw->sent.front().client_order_id != first.client_order_id);
    assert((raw->sent.front().client_order_id & 0xFFFFFFFFULL) > (first.client_order_id & 0xFFFFFFFFULL));
    std::remove(path.c_str());
}

void test_multiple_instances_share_persistent_sequence() {
    const auto path = wal_path("sequence");
    std::remove(path.c_str());
    std::unordered_set<uint64_t> ids;
    uint64_t highest_sequence = 0;
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        raw->events = startup();
        add_events(*raw, startup(kInstance + 1));
        add_events(*raw, signal_market(2, 99'000));
        T0Process process(std::move(transport));
        assert(process.configure_wal(path, false));
        assert(process.run_once(2) == 8);
        assert(raw->sent.size() == 2);
        for (const auto& order : raw->sent) {
            assert(ids.insert(order.client_order_id).second);
            assert((order.client_order_id >> 63) == 1);
            highest_sequence = std::max(highest_sequence, order.client_order_id & 0xFFFFFFFFULL);
            raw->events.push_back(report(order, lumin::wire::RptType::kFill, order.qty));
        }
        assert(process.run_once(3) == 2);
    }
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    T0Process recovered(std::move(transport));
    assert(recovered.configure_wal(path, true));
    add_events(*raw, signal_market(4, 99'000));
    assert(recovered.run_once(4) == 4);
    assert(raw->sent.size() == 2);
    for (const auto& order : raw->sent) {
        assert(ids.insert(order.client_order_id).second);
        assert((order.client_order_id & 0xFFFFFFFFULL) > highest_sequence);
    }
    std::remove(path.c_str());
}

void test_partial_publish_does_not_commit_twice() {
    const auto path = wal_path("partial");
    std::remove(path.c_str());
    std::unordered_set<uint64_t> original_ids;
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        raw->events = startup();
        add_events(*raw, startup(kInstance + 1));
        add_events(*raw, signal_market(2, 99'000));
        raw->fail_on_publish = 2;
        raw->before_publish = [&](const auto& order) { original_ids.insert(order.client_order_id); };
        T0Process process(std::move(transport));
        assert(process.configure_wal(path, false));
        assert(process.run_once(2) == 8);
        assert(raw->sent.size() == 1 && process.pending_orders() == 1);
        raw->fail_on_publish = 0;
        assert(process.run_once(3) == 0);
        assert(raw->sent.size() == 2 && process.pending_orders() == 0);
        assert(!process.persistence_failed());
    }
    assert(original_ids.size() == 2);
    size_t decisions = 0;
    lumin::t0::Journal journal(path);
    assert(journal.replay([&](uint64_t, const std::string& value, int64_t) {
        Event event;
        assert(lumin::t0::decode_event(value, event));
        if (event.type == EventType::ChildDecision) ++decisions;
    }));
    assert(decisions == 2);
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    T0Process recovered(std::move(transport));
    assert(recovered.configure_wal(path, true));
    assert(recovered.pending_orders() == 2);
    recovered.run_once(4);
    assert(raw->sent.size() == 2);
    for (const auto& order : raw->sent) assert(original_ids.count(order.client_order_id) == 1);
    std::remove(path.c_str());
}

void test_pause_stop_cancel_after_original_across_restart(uint8_t action, bool acknowledged) {
    const auto path = wal_path((action == 3) ? (acknowledged ? "pause-ack" : "pause") : "stop");
    std::remove(path.c_str());
    lumin::wire::ChildOrderMsg original{};
    {
        auto transport = std::make_unique<Transport>();
        auto* raw = transport.get();
        raw->events = startup();
        add_events(*raw, signal_market(2, 99'000));
        raw->fail_publish = !acknowledged;
        raw->before_publish = [&](const auto& order) { original = order; };
        T0Process process(std::move(transport));
        assert(process.configure_wal(path, false));
        assert(process.run_once(2) == 4);
        if (acknowledged) {
            raw->events.push_back(report(original, lumin::wire::RptType::kAck));
            assert(process.run_once(3) == 1);
        }
        raw->fail_cancel = true;
        raw->events.push_back(control(kInstance, action));
        process.run_once(3);
        assert(raw->cancels.empty());
        assert(raw->releases.empty());
        assert(!process.persistence_failed());
        // This also covers a control committed before its cancel was sent.
    }
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    T0Process recovered(std::move(transport));
    assert(recovered.configure_wal(path, true));
    recovered.run_once(4);
    assert(raw->sent.size() == (acknowledged ? 0U : 1U));
    assert(raw->cancels.size() == 1);
    assert(raw->cancels.front().client_order_id == original.client_order_id);
    const auto expected = acknowledged ? std::vector<char>{'C'} :
        (action == 5 ? std::vector<char>{'O', 'C', 'R'} : std::vector<char>{'O', 'C'});
    assert(raw->output_order == expected);
    raw->events.push_back(report(original, lumin::wire::RptType::kCancelled));
    assert(recovered.run_once(5) == 1);
    T0Process terminated;
    assert(terminated.configure_wal(path, true));
    assert(terminated.pending_orders() == 0);
    assert(terminated.runtime().find(kInstance)->pending_qty() == 0);
    std::remove(path.c_str());
}

void test_cancel_reject_does_not_confirm_delivery() {
    const auto path = wal_path("cancel-rejected");
    std::remove(path.c_str());
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    raw->events = startup();
    add_events(*raw, signal_market(2, 99'000));
    raw->fail_publish = true;
    lumin::wire::ChildOrderMsg original{};
    raw->before_publish = [&](const auto& order) { original = order; };
    T0Process process(std::move(transport));
    assert(process.configure_wal(path, false));
    assert(process.run_once(2) == 4);
    raw->events.push_back(report(original, lumin::wire::RptType::kCancelRejected));
    assert(process.run_once(3) == 1);
    assert(process.pending_orders() == 1);
    T0Process recovered;
    assert(recovered.configure_wal(path, true));
    assert(recovered.pending_orders() == 1);
    std::remove(path.c_str());
}

void test_decision_commit_failure_never_publishes() {
    const auto path = wal_path("failed-commit");
    const auto saved_path = path + ".saved";
    std::filesystem::remove_all(path);
    std::filesystem::remove(saved_path);
    auto transport = std::make_unique<Transport>();
    auto* raw = transport.get();
    raw->events = startup();
    add_events(*raw, signal_market(2, 99'000));
    // All input is committed before signal publication. Make only the child
    // decision append fail to exercise the last boundary before order output.
    raw->on_t0_event = [&] {
        std::filesystem::rename(path, saved_path);
        std::filesystem::create_directory(path);
    };
    T0Process process(std::move(transport));
    assert(process.configure_wal(path, false));
    assert(process.run_once(2) == 4);
    assert(process.persistence_failed() && process.stopping());
    assert(raw->sent.empty() && raw->publish_attempts == 0);
    assert(process.run_once(3) == 0);
    assert(raw->sent.empty());
    std::filesystem::remove_all(path);
    std::filesystem::remove(saved_path);
}

void test_legacy_reports_require_reconciliation() {
    const auto path = wal_path("legacy");
    std::remove(path.c_str());
    lumin::t0::Journal journal(path);
    for (const auto& event : startup()) {
        std::string encoded;
        assert(lumin::t0::encode_event(event, encoded));
        assert(journal.append(event.t0_instance_id, encoded, event.now_ns));
    }
    // Old control-only journals remain readable.
    T0Process controls_only;
    assert(controls_only.configure_wal(path, true));
    lumin::wire::ChildOrderMsg legacy{};
    legacy.parent_id = kInstance;
    legacy.client_order_id = 0x8001000100001234ULL;
    const auto event = report(legacy, lumin::wire::RptType::kAck);
    std::string encoded;
    assert(lumin::t0::encode_event(event, encoded));
    assert(journal.append(event.t0_instance_id, encoded, event.now_ns));
    T0Process incomplete;
    std::string error;
    assert(!incomplete.configure_wal(path, true, &error));
    assert(error.find("without child decisions") != std::string::npos);
    assert(incomplete.persistence_failed() && incomplete.stopping());
    assert(incomplete.run_once(4) == 0);
    std::remove(path.c_str());
}
}  // namespace

int main() {
    test_unsent_and_sent_unconfirmed_survive_restart(true);
    test_unsent_and_sent_unconfirmed_survive_restart(false);
    test_ack_and_fill_restore_pending_state();
    test_multiple_instances_share_persistent_sequence();
    test_partial_publish_does_not_commit_twice();
    test_pause_stop_cancel_after_original_across_restart(3, false);
    test_pause_stop_cancel_after_original_across_restart(3, true);
    test_pause_stop_cancel_after_original_across_restart(5, false);
    test_cancel_reject_does_not_confirm_delivery();
    test_decision_commit_failure_never_publishes();
    test_legacy_reports_require_reconciliation();
}
