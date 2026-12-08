#pragma once

#include <cstdint>
#include <cstddef>
#include <string>

#include "comm/id_registry.h"
#include "gateway/common/frame_publisher.h"
#include "market_data/bar/bar_pipeline.h"
#include "market_data/replay/replay_source.h"

namespace lumin::market_data {

struct ReplayConfig {
    MemoryType type = MemoryType::Shared;
    std::string snapshot_topic = lumin::gw::kTopicMdSnapshot;
    std::string signal_topic = lumin::gw::kTopicMdSignal;
    std::string snapshot_path;
    std::string signal_path;
    int interval_ms = 100;
    // Process replay can create Shared channels before all consumers finish
    // subscribing. Keep the default zero for library callers and tests.
    int start_delay_ms = 0;
    bool once = false;
    BarConfig bars{};
    lumin::gw::Timing timing{};
};

template <typename SnapshotPub, typename SnapshotSub, typename SignalPub, typename SignalSub>
class ReplayGateway {
  public:
    int init(const ReplayConfig& config, std::string* error)
    {
        config_ = config;
        if (!config.timing.valid()) {
            if (error != nullptr) *error = "timing values must be positive";
            return 1;
        }
        if (source_.load_snapshots(config.snapshot_path, error) != 0) return 1;
        if (!config.signal_path.empty() && source_.load_signals(config.signal_path, error) != 0) return 1;
        if (!config.bars.journal_file.empty() && bars_.init(config.bars, error) != 0) return 1;
        const auto boot = lumin::gw::generate_boot_id();
        snapshots_.set_boot_id(boot);
        signals_.set_boot_id(boot);
        snapshots_.set_src_id(comm::kSrcMdGateway);
        signals_.set_src_id(comm::kSrcMdGateway);
        if (snapshots_.create_or_recover(lumin::gw::kCapMdSnapshot, config.snapshot_topic, config.type, config.timing) != 0) {
            if (error != nullptr) *error = "cannot create snapshot channel";
            return 1;
        }
        if (signals_.create_or_recover(lumin::gw::kCapMdSignal, config.signal_topic, config.type, config.timing) != 0) {
            if (error != nullptr) *error = "cannot create signal channel";
            return 1;
        }
        snapshot_index_ = signal_index_ = 0;
        start_mono_ns_ = get_ns_monotonic();
        return 0;
    }

    int step(uint64_t now_mono_ns)
    {
        if (bars_.failed()) return 1;
        const uint64_t delay_ns = static_cast<uint64_t>(config_.start_delay_ms) * 1'000'000ULL;
        if (now_mono_ns < start_mono_ns_ || now_mono_ns - start_mono_ns_ < delay_ns) {
            return 0;
        }
        if (snapshot_index_ < source_.snapshots().size()) {
            const auto& value = source_.snapshots()[snapshot_index_].value;
            const int result = snapshots_.push(static_cast<uint16_t>(comm::MsgType::kMdL1Snapshot),
                                                comm::kSrcMdGateway, &value, sizeof(value));
            if (result != 0) return result;
            if (!config_.bars.journal_file.empty() && !bars_.submit(value)) return 1;
            ++snapshot_index_;
        }
        if (signal_index_ < source_.signals().size()) {
            const auto& value = source_.signals()[signal_index_].value;
            const int result = signals_.push(static_cast<uint16_t>(comm::MsgType::kMdSignal),
                                              comm::kSrcMdGateway, &value, sizeof(value));
            if (result != 0) return result;
            ++signal_index_;
        }
        if (done() && finish_bars() != 0) return 1;
        int result = snapshots_.send_heartbeat_if_due(now_mono_ns);
        if (result != 0) return result;
        return signals_.send_heartbeat_if_due(now_mono_ns);
    }

    int finish_bars()
    {
        if (bars_finished_) return bars_.failed() ? 1 : 0;
        bars_finished_ = true;
        return bars_.finish() ? 0 : 1;
    }

    bool done() const
    {
        return snapshot_index_ >= source_.snapshots().size() && signal_index_ >= source_.signals().size();
    }

    void* snapshot_shm() const { return snapshots_.shm(); }
    void* signal_shm() const { return signals_.shm(); }
    uint64_t snapshot_count() const { return snapshot_index_; }
    uint64_t signal_count() const { return signal_index_; }
    const ReplaySource& source() const { return source_; }

  private:
    ReplayConfig config_{};
    ReplaySource source_;
    BarPipeline bars_;
    bool bars_finished_{false};
    lumin::gw::FramePublisher<SnapshotPub, SnapshotSub> snapshots_;
    lumin::gw::FramePublisher<SignalPub, SignalSub> signals_;
    size_t snapshot_index_ = 0;
    size_t signal_index_ = 0;
    uint64_t start_mono_ns_ = 0;
};

}  // namespace lumin::market_data
