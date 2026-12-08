#include "strategy_engine/runtime/process.hpp"

#include <cassert>
#include <cstring>
#include <memory>
#include <vector>

#include "strategy_engine/state/state_store.hpp"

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

class FailingStateStore final : public IStrategyStateStore {
public:
    bool load(uint64_t, StrategySnapshot& snapshot) override
    {
        snapshot = StrategySnapshot{};
        return true;
    }
    bool commit(const StrategySnapshot&) override { return false; }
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

void test_vwap_and_smart_adapt_to_volume()
{
    auto transport = std::make_unique<Transport>();
    auto* out = transport.get();
    StrategyProcess process(std::move(transport));
    assert(process.submit(Input{InputKind::EntityControl, control(54, AlgoKind::Vwap, Action::Create, 100), {}, {}}));
    assert(process.submit(Input{InputKind::EntityControl, control(54, AlgoKind::Vwap, Action::Start), {}, {}}));
    assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(54, 1)}));
    assert(process.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));
    process.run_once(1);
    // First market point establishes the volume profile and emits no child.
    bool first_order = false;
    for (const auto& item : out->outputs) first_order |= item.kind == OutputKind::ChildOrder;
    assert(!first_order);
    assert(process.submit(Input{InputKind::Market, {}, market(2, 2000), {}}));
    process.run_once(10'000'001LL);
    bool vwap_order = false;
    for (const auto& item : out->outputs) {
        if (item.kind == OutputKind::ChildOrder) {
            vwap_order = true;
            assert(item.child_order.source == static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoVwap));
        }
    }
    assert(vwap_order);

    auto smart_transport = std::make_unique<Transport>();
    auto* smart_out = smart_transport.get();
    StrategyProcess smart(std::move(smart_transport));
    assert(smart.submit(Input{InputKind::EntityControl, control(55, AlgoKind::Smart, Action::Create, 100), {}, {}}));
    assert(smart.submit(Input{InputKind::EntityControl, control(55, AlgoKind::Smart, Action::Start), {}, {}}));
    assert(smart.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(55, 1)}));
    auto thin = market(1, 1000);
    thin.asks[0].qty = 2000;
    thin.bids[0].qty = 100;
    assert(smart.submit(Input{InputKind::Market, {}, thin, {}}));
    smart.run_once(1);
    thin = market(2, 2000);
    thin.asks[0].qty = 2000;
    thin.bids[0].qty = 100;
    assert(smart.submit(Input{InputKind::Market, {}, thin, {}}));
    smart.run_once(10'000'001LL);
    bool smart_order = false;
    for (const auto& item : smart_out->outputs) {
        if (item.kind == OutputKind::ChildOrder) {
            smart_order = true;
            assert(item.child_order.source == static_cast<uint8_t>(lumin::wire::IntentSource::kAlgoSmart));
        }
    }
    assert(smart_order);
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
    end.resync.record_count = 0;
    assert(process.submit(end));
    assert(!process.resyncing());
    process.run_once(1);
    bool emitted_order = false;
    for (const auto& item : out->outputs) emitted_order |= item.kind == OutputKind::ChildOrder;
    assert(emitted_order);
}

void test_resync_record_count_and_boot_are_validated()
{
    StrategyProcess process;
    Input begin{};
    begin.kind = InputKind::ResyncBegin;
    begin.resync.boot_id = 21;
    assert(process.submit(begin));
    Input end{};
    end.kind = InputKind::ResyncEnd;
    end.resync.boot_id = 21;
    end.resync.record_count = 1;
    assert(!process.submit(end));
    assert(process.resyncing());
    assert(process.durable_failure());

    StrategyProcess boot_mismatch;
    begin.resync.boot_id = 22;
    assert(boot_mismatch.submit(begin));
    end.resync.boot_id = 23;
    end.resync.record_count = 0;
    assert(!boot_mismatch.submit(end));
    assert(boot_mismatch.resyncing());
    assert(boot_mismatch.durable_failure());
}

void test_strategy_snapshot_round_trip()
{
    StrategySnapshot snapshot;
    snapshot.config.parent_id = 48;
    snapshot.config.acct_id = 7;
    snapshot.config.prod_id = 1;
    snapshot.config.symbol = "600519";
    snapshot.config.side = static_cast<uint8_t>(lumin::wire::Side::kBuy);
    snapshot.config.algo = AlgoKind::Pov;
    snapshot.config.total_qty = 1000;
    snapshot.config.time_start_ns = 10;
    snapshot.config.time_end_ns = 20;
    snapshot.config.slice_interval_ns = 7;
    snapshot.config.price_lo = 1'230'000;
    snapshot.config.price_hi = 1'250'000;
    snapshot.config.price_protect_ppm = 20'000;
    snapshot.config.max_orders_per_slice = 3;
    snapshot.config.jitter_ppm = 15'000;
    snapshot.config.participation_ppm = 250'000;
    snapshot.config.depth_cap_ppm = 400'000;
    snapshot.status = ParentStatus::Running;
    snapshot.market = MarketData{"600519", 11, 1234000, 900, 100, 120};
    snapshot.has_market = true;
    snapshot.start_requested = true;
    snapshot.reservation_pending = true;
    snapshot.reservation_held = true;
    snapshot.reservation_request_id = 3;
    snapshot.reserve_request_id = 2;
    snapshot.release_request_id = 4;
    snapshot.filled_qty = 250;
    snapshot.avg_fill_price_e4 = 1233000;
    snapshot.next_slice_ns = 15;
    snapshot.next_client_order_seq = 8;
    snapshot.pending.push_back({101, 50});
    snapshot.processed_reports = {4, 5, 6};
    lumin::wire::ChildOrderMsg outbox_order{};
    outbox_order.parent_id = snapshot.config.parent_id;
    outbox_order.client_order_id = 101;
    outbox_order.qty = 50;
    outbox_order.price = 1'234'000;
    snapshot.outbox.push_back(
        {static_cast<uint8_t>(OutputKind::ChildOrder),
         std::string(reinterpret_cast<const char*>(&outbox_order), sizeof(outbox_order))});

    const std::string encoded = encode_strategy_snapshot(snapshot);
    assert(!encoded.empty());
    StrategySnapshot decoded;
    assert(decode_strategy_snapshot(encoded, decoded));
    assert(decoded.config.parent_id == snapshot.config.parent_id);
    assert(decoded.config.symbol == snapshot.config.symbol);
    assert(decoded.status == snapshot.status);
    assert(decoded.market.last_e4 == snapshot.market.last_e4);
    assert(decoded.config.price_lo == snapshot.config.price_lo);
    assert(decoded.config.price_hi == snapshot.config.price_hi);
    assert(decoded.config.participation_ppm == snapshot.config.participation_ppm);
    assert(decoded.reservation_pending);
    assert(decoded.reservation_held);
    assert(decoded.release_request_id == snapshot.release_request_id);
    assert(decoded.pending.size() == 1 && decoded.pending[0].client_order_id == 101);
    assert(decoded.processed_reports.size() == 3);
    assert(decoded.outbox.size() == 1 && decoded.outbox[0].kind == static_cast<uint8_t>(OutputKind::ChildOrder));
    assert(decoded.outbox[0].payload.size() == sizeof(lumin::wire::ChildOrderMsg));

    // A v1 snapshot predates the outbox field. It must remain readable during
    // a rolling upgrade and will be rewritten as v2 on the next commit.
    auto legacy_source = snapshot;
    legacy_source.outbox.clear();
    std::string legacy = encode_strategy_snapshot(legacy_source);
    legacy[4] = 1;
    legacy[5] = legacy[6] = legacy[7] = 0;
    legacy.resize(legacy.size() - sizeof(uint32_t));
    StrategySnapshot legacy_decoded;
    assert(decode_strategy_snapshot(legacy, legacy_decoded));
    assert(legacy_decoded.version == StrategySnapshot::kLegacyVersion);
    assert(legacy_decoded.outbox.empty());

    MemoryStrategyStateStore store;
    assert(store.commit(snapshot));
    StrategySnapshot restored;
    assert(store.load(snapshot.config.parent_id, restored));
    assert(restored.filled_qty == snapshot.filled_qty);
    assert(restored.next_client_order_seq == snapshot.next_client_order_seq);
    assert(!decode_strategy_snapshot("bad", restored));
}

void test_strategy_snapshot_rejects_duplicate_keys_and_preserves_output()
{
    StrategySnapshot duplicate_reports;
    duplicate_reports.config.parent_id = 49;
    duplicate_reports.config.symbol = "600519";
    duplicate_reports.config.algo = AlgoKind::Twap;
    duplicate_reports.config.total_qty = 100;
    duplicate_reports.config.time_end_ns = 10;
    duplicate_reports.next_client_order_seq = 2;
    duplicate_reports.processed_reports = {7, 7};
    const std::string duplicate_report_data = encode_strategy_snapshot(duplicate_reports);
    StrategySnapshot output;
    output.config.parent_id = 999;
    output.config.symbol = "sentinel";
    output.filled_qty = 77;
    assert(!decode_strategy_snapshot(duplicate_report_data, output));
    assert(output.config.parent_id == 999);
    assert(output.config.symbol == "sentinel");
    assert(output.filled_qty == 77);

    StrategySnapshot duplicate_pending = duplicate_reports;
    duplicate_pending.processed_reports.clear();
    duplicate_pending.pending = {{101, 10}, {101, 5}};
    const std::string duplicate_pending_data = encode_strategy_snapshot(duplicate_pending);
    assert(!decode_strategy_snapshot(duplicate_pending_data, output));
    assert(output.config.parent_id == 999);
    assert(output.config.symbol == "sentinel");
    assert(output.filled_qty == 77);
}

void test_strategy_process_restart_restores_executor()
{
    auto store = std::make_shared<MemoryStrategyStateStore>();
    StrategySnapshot before;
    {
        StrategyProcess process(nullptr, store);
        assert(process.submit(Input{InputKind::EntityControl, control(50, AlgoKind::Twap, Action::Create), {}, {}}));
        assert(process.submit(Input{InputKind::EntityControl, control(50, AlgoKind::Twap, Action::Start), {}, {}}));
        assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(50, 1)}));
        assert(process.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));
        process.run_once(1);
        before = process.find(50)->durable_snapshot();
        assert(before.config.parent_id == 50);
        assert(before.status == ParentStatus::Running);
        assert(!before.pending.empty());
        assert(before.next_client_order_id > 1);
    }

    StrategyProcess restored(nullptr, store);
    assert(!restored.durable_failure());
    assert(restored.executor_count() == 1);
    auto* executor = restored.find(50);
    assert(executor != nullptr);
    const auto after = executor->durable_snapshot();
    assert(after.pending.size() == before.pending.size());
    assert(after.next_client_order_seq == before.next_client_order_seq);
    assert(after.next_client_order_id == before.next_client_order_id);

    lumin::wire::ExecutionReport fill{};
    fill.parent_id = 50;
    fill.client_order_id = before.pending.front().client_order_id;
    fill.report_seq = 77;
    fill.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    fill.qty = 5;
    fill.price = 1'688'0000;
    assert(restored.submit(Input{InputKind::ExecutionReport, {}, {}, fill}));
    const auto filled = restored.find(50)->snapshot().filled_qty;
    assert(filled == 5);
    assert(restored.submit(Input{InputKind::ExecutionReport, {}, {}, fill}));
    assert(restored.find(50)->snapshot().filled_qty == filled);
}

void test_strategy_process_requeues_pending_outbox()
{
    auto store = std::make_shared<MemoryStrategyStateStore>();
    {
        StrategyProcess process(nullptr, store);
        assert(process.submit(Input{InputKind::EntityControl, control(53, AlgoKind::Twap, Action::Create), {}, {}}));
        assert(process.submit(Input{InputKind::EntityControl, control(53, AlgoKind::Twap, Action::Start), {}, {}}));
        assert(process.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(53, 1)}));
        assert(process.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));
        process.run_once(1);
        StrategySnapshot snapshot;
        assert(store->load(53, snapshot));
        assert(!snapshot.pending.empty());
    }
    auto transport = std::make_unique<Transport>();
    auto* output = transport.get();
    StrategyProcess restored(std::move(transport), store);
    restored.run_once(2);
    bool retried = false;
    for (const auto& item : output->outputs) retried |= item.kind == OutputKind::ChildOrder;
    assert(retried);
}

void test_memory_strategy_store_missing_parent_is_empty()
{
    MemoryStrategyStateStore store;
    StrategySnapshot snapshot;
    snapshot.config.parent_id = 123;
    snapshot.filled_qty = 9;
    assert(store.load(123, snapshot));
    assert(snapshot.config.parent_id == 0);
    assert(snapshot.filled_qty == 0);
}

void test_strategy_process_restores_pending_children()
{
    auto store = std::make_shared<MemoryStrategyStateStore>();
    auto transport = std::make_unique<Transport>();
    auto* first_output = transport.get();
    StrategyProcess first(std::move(transport), store);
    assert(first.submit(Input{InputKind::EntityControl, control(50, AlgoKind::Twap, Action::Create), {}, {}}));
    assert(first.submit(Input{InputKind::EntityControl, control(50, AlgoKind::Twap, Action::Start), {}, {}}));
    assert(first.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(50, 1)}));
    assert(first.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));
    first.run_once(1);
    uint64_t child_id = 0;
    for (const auto& output : first_output->outputs) {
        if (output.kind == OutputKind::ChildOrder) {
            child_id = output.child_order.client_order_id;
            break;
        }
    }
    assert(child_id != 0);

    auto restored_transport = std::make_unique<Transport>();
    StrategyProcess restored(std::move(restored_transport), store);
    assert(restored.find(50) != nullptr);
    assert(restored.find(50)->snapshot().outstanding_qty > 0);
    lumin::wire::ExecutionReport report{};
    report.parent_id = 50;
    report.client_order_id = child_id;
    report.report_seq = 77;
    report.rpt_type = static_cast<uint8_t>(lumin::wire::RptType::kFill);
    report.qty = 5;
    report.price = 1'688'0000;
    assert(restored.submit(Input{InputKind::ExecutionReport, {}, {}, report}));
    const int64_t filled_after_first = restored.find(50)->snapshot().filled_qty;
    assert(filled_after_first == 5);
    assert(restored.submit(Input{InputKind::ExecutionReport, {}, {}, report}));
    assert(restored.find(50)->snapshot().filled_qty == filled_after_first);
}

void test_strategy_process_commit_failure_is_fail_closed()
{
    auto store = std::make_shared<FailingStateStore>();
    auto transport = std::make_unique<Transport>();
    auto* output = transport.get();
    StrategyProcess process(std::move(transport), store);
    assert(!process.submit(Input{InputKind::EntityControl, control(51, AlgoKind::Twap, Action::Create), {}, {}}));
    assert(process.durable_failure());
    assert(process.stopping());
    assert(process.run() == 1);
    assert(output->outputs.empty());
}

void test_strategy_process_restores_pov_volume_cursor()
{
    auto store = std::make_shared<MemoryStrategyStateStore>();
    auto transport = std::make_unique<Transport>();
    StrategyProcess first(std::move(transport), store);
    assert(first.submit(Input{InputKind::EntityControl, control(52, AlgoKind::Pov, Action::Create), {}, {}}));
    assert(first.submit(Input{InputKind::EntityControl, control(52, AlgoKind::Pov, Action::Start), {}, {}}));
    assert(first.submit(Input{InputKind::ReservationEvent, {}, {}, {}, reserved(52, 1)}));
    assert(first.submit(Input{InputKind::Market, {}, market(1, 1000), {}}));
    first.run_once(1);
    StrategySnapshot snapshot;
    assert(store->load(52, snapshot));
    assert(snapshot.pov_has_volume && snapshot.pov_last_volume == 1000);

    auto restored_transport = std::make_unique<Transport>();
    auto* output = restored_transport.get();
    StrategyProcess restored(std::move(restored_transport), store);
    assert(restored.submit(Input{InputKind::Market, {}, market(2, 2000), {}}));
    restored.run_once(10'000'001LL);
    bool emitted = false;
    for (const auto& item : output->outputs) emitted |= item.kind == OutputKind::ChildOrder;
    assert(emitted);
}

}  // namespace

int main() {
    test_twap();
    test_pov_and_stop();
    test_vwap_and_smart_adapt_to_volume();
    test_reservation_rejection_blocks_orders();
    test_terminal_window_releases_reservation();
    test_delayed_reservation_reply_is_released_after_stop();
    test_resync_pauses_timer_outputs();
    test_resync_record_count_and_boot_are_validated();
    test_strategy_snapshot_round_trip();
    test_strategy_snapshot_rejects_duplicate_keys_and_preserves_output();
    test_strategy_process_restart_restores_executor();
    test_strategy_process_requeues_pending_outbox();
    test_memory_strategy_store_missing_parent_is_empty();
    test_strategy_process_restores_pending_children();
    test_strategy_process_commit_failure_is_fail_closed();
    test_strategy_process_restores_pov_volume_cursor();
    return 0;
}
