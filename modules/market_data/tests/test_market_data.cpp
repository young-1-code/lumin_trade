#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unistd.h>
#include <string>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "channel.hpp"
#include "spsc_channel.hpp"
#pragma GCC diagnostic pop

#include "comm/id_registry.h"
#include "comm/wire/md_msgs.h"
#include "gateway/common/frame_subscriber.h"
#include "market_data/replay/replay_gateway.h"

namespace {
using App = lumin::market_data::ReplayGateway<SpscPublisher, SpscSubscriber, SpscPublisher, SpscSubscriber>;
void test_source(const std::string& snapshots, const std::string& signals)
{
    lumin::market_data::ReplayConfig config;
    config.type = MemoryType::Thread;
    config.snapshot_path = snapshots;
    config.signal_path = signals;
    config.snapshot_topic = "market-data-test-snapshot";
    config.signal_topic = "market-data-test-signal";
    config.timing.heartbeat_ms = 60'000;

    App app;
    std::string error;
    if (app.init(config, &error) != 0) {
        std::fprintf(stderr, "md gateway init: %s\\n", error.c_str());
        assert(false);
    }
    SpscSubscriber snapshot_sub;
    SpscSubscriber signal_sub;
    assert(snapshot_sub.subscribe(app.snapshot_shm()) == channel_status::kOk);
    assert(signal_sub.subscribe(app.signal_shm()) == channel_status::kOk);
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.done());
    assert(app.snapshot_count() == 2);
    assert(app.signal_count() == 1);

    lumin::gw::FrameSubscriber<SpscSubscriber> snapshot_reader;
    lumin::gw::FrameSubscriber<SpscSubscriber> signal_reader;
    lumin::gw::Timing timing;
    timing.silence_ms = 60'000;
    // FrameSubscriber cannot share a subscriber slot with the raw subscribers;
    // consume using the already attached raw subscribers below.
    (void)snapshot_reader;
    (void)signal_reader;
    char frame[lumin::wire::kFrameHeaderSize + lumin::gw::kMaxFrameBody]{};
    lumin::wire::MsgHeader header{};
    assert(snapshot_sub.try_pop(frame, lumin::wire::kFrameHeaderSize) == channel_status::kOk);
    std::memcpy(&header, frame, sizeof(header));
    assert(header.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kMdL1Snapshot));
    assert(header.body_len == sizeof(lumin::wire::MdL1Snapshot));
    assert(snapshot_sub.try_pop(frame + lumin::wire::kFrameHeaderSize, header.body_len) == channel_status::kOk);
    const char* decoded = nullptr;
    lumin::wire::MsgHeader checked{};
    assert(lumin::wire::decode_frame(frame, lumin::wire::kFrameHeaderSize + header.body_len, checked, decoded) == 0);
    lumin::wire::MdL1Snapshot snapshot{};
    std::memcpy(&snapshot, decoded, sizeof(snapshot));
    assert(snapshot.md_seq == 1);
    assert(snapshot.last == 1710 * 10000);
    assert(snapshot.total_amount == 171000000LL * 10000);

    assert(signal_sub.try_pop(frame, lumin::wire::kFrameHeaderSize) == channel_status::kOk);
    std::memcpy(&header, frame, sizeof(header));
    assert(header.msg_type == static_cast<uint16_t>(lumin::comm::MsgType::kMdSignal));
    assert(signal_sub.try_pop(frame + lumin::wire::kFrameHeaderSize, header.body_len) == channel_status::kOk);
    assert(lumin::wire::decode_frame(frame, lumin::wire::kFrameHeaderSize + header.body_len, checked, decoded) == 0);
    lumin::wire::MdSignal signal{};
    std::memcpy(&signal, decoded, sizeof(signal));
    assert(signal.direction == 1);
    assert(signal.confidence_ppm == 900000);
    assert(signal.source == 1);
}

void test_gateway_bar_output()
{
    const std::string prefix = "/tmp/lumin-md-bars-" + std::to_string(::getpid());
    const std::string csv = prefix + ".csv";
    const std::string journal = prefix + ".jsonl";
    std::remove(journal.c_str());
    {
        std::ofstream out(csv);
        out << "symbol,ts_ns,open,high,low,last,pre_close,total_volume,total_amount\n"
               "600519,1795656601000000000,10,10,10,10,10,100,1000\n"
               "600519,1795656661000000000,10,11,10,11,10,150,1550\n";
    }
    lumin::market_data::ReplayConfig config;
    config.type = MemoryType::Thread;
    config.snapshot_path = csv;
    config.snapshot_topic = "md-bars-snapshot-" + std::to_string(::getpid());
    config.signal_topic = "md-bars-signal-" + std::to_string(::getpid());
    config.bars.journal_file = journal;
    config.timing.heartbeat_ms = 60'000;
    App app;
    std::string error;
    assert(app.init(config, &error) == 0);
    SpscSubscriber subscriber;
    assert(subscriber.subscribe(app.snapshot_shm()) == channel_status::kOk);
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.step(get_ns_monotonic()) == 0);
    assert(app.done() && app.finish_bars() == 0);
    std::ifstream input(journal);
    const std::string records((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    assert(records.find("\"event\":\"bar\"") != std::string::npos);
    assert(records.find("\"volume\":\"50\"") != std::string::npos);
    assert(records.find("\"aborted\":false") != std::string::npos);
    input.close();
    std::remove(csv.c_str());
    std::remove(journal.c_str());
}

void test_bad_row()
{
    const std::string path = "/tmp/market-data-bad.csv";
    std::ofstream out(path);
    out << "symbol,ts_ns,open,high,low,last\n600519,bad,1,1,1,1\n";
    out.close();
    lumin::market_data::ReplaySource source;
    std::string error;
    assert(source.load_snapshots(path, &error) != 0);
    assert(!error.empty());
    std::remove(path.c_str());
}

void test_canonical_signal_source()
{
    const std::string path = "/tmp/market-data-signal-source.jsonl";
    std::ofstream out(path);
    out << R"({"signal_id":"00112233445566778899aabbccddeeff","symbol":"600519","ts_ns":1730000000000000000,"direction":-1,"confidence_ppm":700000,"score":-0.7,"model_version":"canonical-v1","signal_source":"cross"})" << '\n';
    out.close();
    lumin::market_data::ReplaySource source;
    std::string error;
    assert(source.load_signals(path, &error) == 0);
    assert(source.signals().size() == 1);
    assert(source.signals().front().value.source == 2);
    std::remove(path.c_str());
}

void test_invalid_calendar_date()
{
    const std::string path = "/tmp/market-data-invalid-date.csv";
    std::ofstream out(path);
    out << "symbol,ts_ns,open,high,low,last\n600519,2026-02-30,1,1,1,1\n";
    out.close();
    lumin::market_data::ReplaySource source;
    std::string error;
    assert(source.load_snapshots(path, &error) != 0);
    assert(!error.empty());
    std::remove(path.c_str());
}

void test_extended_dataset(const std::string& path)
{
    lumin::market_data::ReplaySource source;
    std::string error;
    assert(source.load_snapshots(path, &error) == 0);
    assert(source.snapshots().size() == 300);
    const auto& first = source.snapshots().front().value;
    assert(first.upper_limit > first.pre_close);
    assert(first.lower_limit < first.pre_close);
    assert(first.bids[0].qty > 0);
    assert(first.asks[0].qty > 0);
    assert(first.status_flags != 0);
    assert(source.snapshots()[5].value.md_seq == 2);
}
}  // namespace

int main(int argc, char** argv)
{
    assert(argc == 3 || argc == 4);
    test_source(argv[1], argv[2]);
    test_bad_row();
    test_gateway_bar_output();
    test_canonical_signal_source();
    test_invalid_calendar_date();
    if (argc == 4) test_extended_dataset(argv[3]);
    return 0;
}
