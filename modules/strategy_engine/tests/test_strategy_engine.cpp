#include "lumin/strategy_engine/process.hpp"

#include <cassert>
#include <cstring>
#include <memory>
#include <vector>

using namespace lumin::strategy;

namespace {

class Transport final : public IProcessTransport {
public:
    std::vector<Output> outputs;
    bool poll(Input&) override { return false; }
    bool publish(const Output& output) override {
        outputs.push_back(output);
        return true;
    }
};

lumin::wire::EntityCtrl control(uint64_t id, AlgoKind algo, Action action, int64_t qty = 100) {
    lumin::wire::EntityCtrl result{};
    result.ctrl_id = id + 1000;
    result.entity_id = id;
    result.acct_id = 7;
    result.prod_id = 1;
    result.entity = 1;
    result.action = static_cast<uint8_t>(action);
    result.algo = static_cast<uint8_t>(algo);
    result.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    result.total_qty = qty;
    result.time_start_ns = 0;
    result.time_end_ns = 20'000'000LL;
    std::strncpy(result.symbol, "600519", sizeof(result.symbol) - 1);
    result.params[0] = {1001, 1, 0, 10};
    result.params[1] = {1002, 1, 0, 2};
    result.params[2] = {1201, 2, 0, 200'000};
    result.params[3] = {1202, 2, 0, 500'000};
    return result;
}

lumin::wire::MdL1Snapshot market(int64_t ts, int64_t volume) {
    lumin::wire::MdL1Snapshot result{};
    std::strncpy(result.symbol, "600519", sizeof(result.symbol) - 1);
    result.ts_ns = ts;
    result.last = 1'688'0000;
    result.total_volume = volume;
    result.asks[0].qty = 1000;
    result.bids[0].qty = 1000;
    return result;
}

lumin::wire::ResvEvent reserved(uint64_t parent_id, uint64_t request_id, uint32_t error = 0) {
    lumin::wire::ResvEvent result{};
    result.parent_id = parent_id;
    result.kind = 1;
    result.evt = 1;
    result.request_id = request_id;
    result.err_code = error;
    result.balance = error == 0 ? 1'000'000'000 : 0;
    return result;
}

void test_twap() {
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    auto create = control(42, AlgoKind::Twap, Action::Create, 100);
    assert(process.submit(Input{InputKind::EntityControl, create, {}, {}}));
    auto start = control(42, AlgoKind::Twap, Action::Start);
    assert(process.submit(Input{InputKind::EntityControl, start, {}, {}}));
    bool reservation_requested = false;
    for (const auto& item : out->outputs) reservation_requested |= item.kind == OutputKind::ReservationRequest;
    assert(reservation_requested);
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(42, 1)}));
    auto md = market(1, 1000);
    assert(process.submit(Input{InputKind::Market, {}, md, {}}));
    process.run_once(1);
    size_t orders = 0;
    int64_t planned = 0;
    uint64_t client_id = 0;
    for (const auto& item : out->outputs) {
        if (item.kind == OutputKind::ChildOrder) {
            ++orders;
            planned += item.child_order.qty;
            client_id = item.child_order.client_order_id;
            assert(item.child_order.source == static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoTwap));
        }
    }
    assert(orders == 2);
    assert(planned == 50);
    lumin::wire::ExecutionReport fill{};
    fill.parent_id = 42;
    fill.client_order_id = client_id;
    fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    fill.report_seq = 1;
    fill.qty = 50;
    fill.price = 1'688'0000;
    assert(process.submit(Input{InputKind::ExecutionReport, {}, {}, fill}));
    assert(process.submit(Input{InputKind::ExecutionReport, {}, {}, fill}));
    assert(process.find(42)->snapshot().filled_qty == 25);
}

void test_pov_and_stop() {
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    auto create = control(43, AlgoKind::Pov, Action::Create, 100);
    assert(process.submit(Input{InputKind::EntityControl, create, {}, {}}));
    auto start = control(43, AlgoKind::Pov, Action::Start);
    assert(process.submit(Input{InputKind::EntityControl, start, {}, {}}));
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(43, 1)}));
    auto md = market(1, 1000);
    process.submit(Input{InputKind::Market, {}, md, {}});
    process.run_once(1);
    md = market(2, 2000);
    process.submit(Input{InputKind::Market, {}, md, {}});
    process.run_once(10'000'001LL);
    bool pov_order = false;
    uint64_t client_id = 0;
    for (const auto& item : out->outputs) {
        if (item.kind == OutputKind::ChildOrder) {
            pov_order = true;
            client_id = item.child_order.client_order_id;
            assert(item.child_order.source == static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoPov));
        }
    }
    assert(pov_order);
    auto stop = control(43, AlgoKind::Pov, Action::Stop);
    assert(process.submit(Input{InputKind::EntityControl, stop, {}, {}}));
    assert(process.find(43)->status() == ParentStatus::Stopped);
    (void)client_id;
}

void test_reservation_rejection_blocks_orders()
{
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    auto create = control(44, AlgoKind::Twap, Action::Create, 100);
    assert(process.submit(Input{InputKind::EntityControl, create, {}, {}}));
    auto start = control(44, AlgoKind::Twap, Action::Start);
    assert(process.submit(Input{InputKind::EntityControl, start, {}, {}}));
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(44, 1, 38002)}));
    assert(process.find(44)->status() == ParentStatus::Rejected);
    auto md = market(1, 1000);
    process.submit(Input{InputKind::Market, {}, md, {}});
    process.run_once(1);
    for (const auto& item : out->outputs) assert(item.kind != OutputKind::ChildOrder);
}

void test_terminal_window_releases_reservation()
{
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    auto create = control(45, AlgoKind::Twap, Action::Create, 100);
    assert(process.submit(Input{InputKind::EntityControl, create, {}, {}}));
    auto start = control(45, AlgoKind::Twap, Action::Start);
    assert(process.submit(Input{InputKind::EntityControl, start, {}, {}}));
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(45, 1)}));
    process.submit(Input{InputKind::Market, {}, market(1, 1000), {}});
    process.run_once(1);
    process.run_once(20'000'000LL);
    assert(process.find(45)->status() == ParentStatus::Stopped);

    bool released = false;
    for (const auto& item : out->outputs) {
        if (item.kind == OutputKind::ReservationRequest && item.reservation_request.op == 2 &&
            item.reservation_request.reason == 3) {
            released = true;
        }
    }
    assert(released);
}

void test_delayed_reservation_reply_is_released_after_stop()
{
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    auto create = control(46, AlgoKind::Twap, Action::Create, 100);
    assert(process.submit(Input{InputKind::EntityControl, create, {}, {}}));
    assert(process.submit(Input{InputKind::EntityControl, control(46, AlgoKind::Twap, Action::Start), {}, {}}));
    assert(process.submit(Input{InputKind::EntityControl, control(46, AlgoKind::Twap, Action::Stop), {}, {}}));
    assert(process.find(46)->status() == ParentStatus::Stopped);
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(46, 1)}));

    size_t releases = 0;
    for (const auto& item : out->outputs) {
        if (item.kind == OutputKind::ReservationRequest && item.reservation_request.op == 2) ++releases;
    }
    assert(releases >= 2);
}

void test_resync_pauses_timer_outputs()
{
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    assert(process.submit(Input{InputKind::EntityControl, control(47, AlgoKind::Twap, Action::Create), {}, {}}));
    assert(process.submit(Input{InputKind::EntityControl, control(47, AlgoKind::Twap, Action::Start), {}, {}}));
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(47, 1)}));
    assert(process.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));

    out->outputs.clear();
    Input begin{};
    begin.kind = InputKind::ResyncBegin;
    begin.resync.boot_id = 11;
    assert(process.submit(begin));
    assert(process.resyncing());
    process.run_once(1);
    assert(out->outputs.empty());

    Input end{};
    end.kind = InputKind::ResyncEnd;
    end.resync.boot_id = 11;
    end.resync.record_count = 1;
    assert(process.submit(end));
    assert(!process.resyncing());
    process.run_once(1);
    bool emitted_order = false;
    for (const auto& item : out->outputs) emitted_order |= item.kind == OutputKind::ChildOrder;
    assert(emitted_order);
}

}  // namespace

int main() {
    test_twap();
    test_pov_and_stop();
    test_reservation_rejection_blocks_orders();
    test_terminal_window_releases_reservation();
    test_delayed_reservation_reply_is_released_after_stop();
    test_resync_pauses_timer_outputs();
    return 0;
}
