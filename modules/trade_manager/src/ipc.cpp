#include "lumin/trade_manager/ipc.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::trade_manager {

IpcTransport::IpcTransport() = default;

IpcTransport::~IpcTransport() = default;

int IpcTransport::init(const IpcConfig& config)
{
    if (initialized_) return kTmErrConflict;
    t0_enabled_ = config.enable_t0;
    const std::string gateway_topic = std::string(gw::kTopicTmGatewayCmd) + config.topic_suffix;
    const std::string strategy_topic = std::string(gw::kTopicTmStrategyCmd) + config.topic_suffix;
    const std::string t0_topic = std::string(gw::kTopicTmT0Cmd) + config.topic_suffix;
    gateway_publisher_.set_src_id(comm::kSrcTradeManager);
    strategy_publisher_.set_src_id(comm::kSrcTradeManager);
    if (gateway_publisher_.create_or_recover(gw::kCapTmGatewayCmd,
                                              gateway_topic,
                                              MemoryType::Shared,
                                              config.timing) != 0)
        return kTmErrRepository;
    if (strategy_publisher_.create_or_recover(gw::kCapTmStrategyCmd,
                                               strategy_topic,
                                               MemoryType::Shared,
                                               config.timing) != 0)
        return kTmErrRepository;
    if (t0_enabled_ && t0_publisher_.create_or_recover(gw::kCapTmT0Cmd,
                                                       t0_topic,
                                                       MemoryType::Shared,
                                                       config.timing) != 0)
        return kTmErrRepository;
    initialized_ = true;
    return 0;
}

int IpcTransport::send(const OutboxRecord& outbox)
{
    if (!initialized_ || outbox.payload_size == 0 || outbox.payload_size > gw::kMaxFrameBody) {
        return kTmErrInvalidArgument;
    }
    if (outbox.route == TradeRoute::kGateway) {
        return gateway_publisher_.push(outbox.msg_type,
                                       comm::kSrcTradeManager,
                                       outbox.payload.data(),
                                       outbox.payload_size);
    }
    if (outbox.route == TradeRoute::kStrategy) {
        return strategy_publisher_.push(outbox.msg_type,
                                        comm::kSrcTradeManager,
                                        outbox.payload.data(),
                                        outbox.payload_size);
    }
    if (outbox.route == TradeRoute::kT0 && t0_enabled_) {
        return t0_publisher_.push(outbox.msg_type,
                                  comm::kSrcTradeManager,
                                  outbox.payload.data(),
                                  outbox.payload_size);
    }
    return kTmErrUnsupported;
}

IpcEventConsumer::IpcEventConsumer() = default;

IpcEventConsumer::~IpcEventConsumer() = default;

int IpcEventConsumer::init(const IpcConfig& config)
{
    if (initialized_) return kTmErrConflict;
    config_ = config;
    t0_enabled_ = config.enable_t0;
    engine_topic_ = std::string(gw::kTopicEngEvt) + config.topic_suffix;
    t0_topic_ = std::string(gw::kTopicT0Evt) + config.topic_suffix;
    gateway_topic_ = std::string(gw::kTopicGwReports) + config.topic_suffix;
    if (engine_subscriber_.subscribe_retry(engine_topic_, gw::PopMode::kCopy, config.timing) != 0) {
        return kTmErrRepository;
    }
    if (t0_enabled_ && t0_subscriber_.subscribe_retry(t0_topic_, gw::PopMode::kCopy, config.timing) != 0) {
        return kTmErrRepository;
    }
    if (gateway_subscriber_.subscribe_retry(gateway_topic_, gw::PopMode::kCopy, config.timing) != 0) {
        return kTmErrRepository;
    }
    initialized_ = true;
    stale_ = false;
    last_recovery_mono_ns_ = 0;
    return 0;
}

size_t IpcEventConsumer::poll(TradeProjector& projector, size_t max_frames)
{
    if (!initialized_ || max_frames == 0) return 0;
    const uint64_t now_mono_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                             std::chrono::steady_clock::now().time_since_epoch())
                                                             .count());
    if (!recover_if_needed(now_mono_ns)) return 0;
    size_t consumed = 0;
    while (consumed < max_frames) {
        gw::Frame frame{};
        const bool engine_turn = engine_first_;
        const int result = engine_turn ? engine_subscriber_.pop_frame(frame) : gateway_subscriber_.pop_frame(frame);
        if (result == channel_status::kWouldBlock) {
            engine_first_ = !engine_first_;
            if (consumed == 0) {
                gw::Frame other{};
                const int other_result = engine_turn ? gateway_subscriber_.pop_frame(other)
                                                    : engine_subscriber_.pop_frame(other);
                if (other_result != 0 && other_result != channel_status::kWouldBlock) return consumed;
                if (other_result == 0) {
                    frame = other;
                    if (engine_turn) {
                        if (!consume_gateway_frame(frame, projector) ||
                            !save_checkpoint("lumin.gw.reports", frame, gateway_subscriber_, projector)) return consumed;
                    } else if (!consume_engine_frame(frame, projector) ||
                               !save_checkpoint("lumin.eng.evt", frame, engine_subscriber_, projector)) {
                        return consumed;
                    }
                    ++consumed;
                    continue;
                }
                gw::Frame t0{};
                const int t0_result = t0_enabled_ ? t0_subscriber_.pop_frame(t0) : channel_status::kWouldBlock;
                if (t0_result != 0 && t0_result != channel_status::kWouldBlock) return consumed;
                if (t0_result == 0) {
                    frame = t0;
                    if (!consume_engine_frame(frame, projector) ||
                        !save_checkpoint("lumin.t0.evt", frame, t0_subscriber_, projector)) {
                        return consumed;
                    }
                    if (t0_subscriber_.take_boot_changed() && !resubscribe_t0()) return consumed;
                    ++consumed;
                    continue;
                }
            }
            break;
        }
        if (result != 0) break;
        const bool accepted = engine_turn ? consume_engine_frame(frame, projector)
                                          : consume_gateway_frame(frame, projector);
        const bool checkpointed = accepted &&
                                  (engine_turn ? save_checkpoint("lumin.eng.evt", frame, engine_subscriber_, projector)
                                               : save_checkpoint("lumin.gw.reports", frame, gateway_subscriber_, projector));
        if (engine_turn && engine_subscriber_.take_boot_changed()) {
            if (!resubscribe_engine()) return consumed;
        } else if (!engine_turn && gateway_subscriber_.take_boot_changed()) {
            if (!resubscribe_gateway()) return consumed;
        }
        engine_first_ = !engine_first_;
        ++consumed;
        if (!accepted || !checkpointed) continue;
    }
    stale_ = engine_subscriber_.silent(now_mono_ns) ||
             (t0_enabled_ && t0_subscriber_.silent(now_mono_ns)) || gateway_subscriber_.silent(now_mono_ns);
    return consumed;
}

bool IpcEventConsumer::recover_if_needed(uint64_t now_mono_ns)
{
    const uint64_t interval = static_cast<uint64_t>(std::max<int64_t>(config_.timing.silence_ms, 1)) * 1'000'000ULL;
    const bool silent = engine_subscriber_.silent(now_mono_ns) ||
                        (t0_enabled_ && t0_subscriber_.silent(now_mono_ns)) || gateway_subscriber_.silent(now_mono_ns);
    const bool boot_changed = engine_subscriber_.take_boot_changed() ||
                              (t0_enabled_ && t0_subscriber_.take_boot_changed()) ||
                              gateway_subscriber_.take_boot_changed();
    if (!silent && !boot_changed) {
        stale_ = false;
        return true;
    }
    stale_ = true;
    if (last_recovery_mono_ns_ != 0 && now_mono_ns - last_recovery_mono_ns_ < interval) return true;
    if (boot_changed || silent) {
        if (!resubscribe_engine() || !resubscribe_t0() || !resubscribe_gateway()) return false;
        last_recovery_mono_ns_ = now_mono_ns;
        ++resubscribe_count_;
        stale_ = false;
    }
    return true;
}

bool IpcEventConsumer::resubscribe_engine()
{
    return engine_subscriber_.resubscribe(engine_topic_, config_.timing) == 0;
}

bool IpcEventConsumer::resubscribe_t0()
{
    return !t0_enabled_ || t0_subscriber_.resubscribe(t0_topic_, config_.timing) == 0;
}

bool IpcEventConsumer::resubscribe_gateway()
{
    return gateway_subscriber_.resubscribe(gateway_topic_, config_.timing) == 0;
}

bool IpcEventConsumer::save_checkpoint(const char* stream_name,
                                        const gw::Frame& frame,
                                        const gw::FrameSubscriber<Subscriber>& subscriber,
                                        TradeProjector& projector)
{
    if (stream_name == nullptr) return false;
    const auto repository = projector.repository();
    if (repository == nullptr) return false;
    StreamCheckpoint checkpoint{};
    checkpoint.stream_name = stream_name;
    checkpoint.source_id = frame.hdr.src_id;
    checkpoint.boot_id = subscriber.boot_id();
    checkpoint.last_seq = frame.hdr.seq;
    checkpoint.holes = subscriber.holes();
    checkpoint.updated_ts_ns = frame.hdr.ts_ns;
    const int result = repository->save_checkpoint(checkpoint);
    if (result != 0) stale_ = true;
    return result == 0;
}

bool IpcEventConsumer::consume_engine_frame(const gw::Frame& frame, TradeProjector& projector)
{
    const uint64_t event_id = frame_event_id(frame.hdr.src_id, frame.hdr.seq, frame.hdr.ts_ns);
    switch (static_cast<comm::MsgType>(frame.hdr.msg_type)) {
        case comm::MsgType::kChildOrder: {
            if (frame.body_len != sizeof(wire::ChildOrderMsg)) return false;
            wire::ChildOrderMsg child{};
            std::memcpy(&child, frame.body, sizeof(child));
            bool applied = false;
            return projector.apply_child_order(child, event_id, applied) == 0;
        }
        case comm::MsgType::kParentState: {
            if (frame.body_len != sizeof(wire::ParentStateMsg)) return false;
            wire::ParentStateMsg state{};
            std::memcpy(&state, frame.body, sizeof(state));
            bool applied = false;
            return projector.apply_parent_state(state, event_id, applied) == 0;
        }
        case comm::MsgType::kProgressSnapshot: {
            if (frame.body_len != sizeof(wire::ProgressSnapshotMsg)) return false;
            wire::ProgressSnapshotMsg progress{};
            std::memcpy(&progress, frame.body, sizeof(progress));
            bool applied = false;
            return projector.apply_progress(progress, event_id, applied) == 0;
        }
        default:
            return true;
    }
}

bool IpcEventConsumer::consume_gateway_frame(const gw::Frame& frame, TradeProjector& projector)
{
    const uint64_t event_id = frame_event_id(frame.hdr.src_id, frame.hdr.seq, frame.hdr.ts_ns);
    switch (static_cast<comm::MsgType>(frame.hdr.msg_type)) {
        case comm::MsgType::kExecReport: {
            if (frame.body_len != sizeof(wire::ExecutionReport)) return false;
            wire::ExecutionReport report{};
            std::memcpy(&report, frame.body, sizeof(report));
            bool applied = false;
            return projector.apply_execution_report(report, event_id, applied) == 0;
        }
        case comm::MsgType::kResvEvent: {
            if (frame.body_len != sizeof(wire::ResvEvent)) return false;
            wire::ResvEvent reservation{};
            std::memcpy(&reservation, frame.body, sizeof(reservation));
            bool applied = false;
            return projector.apply_reservation_event(reservation, event_id, applied) == 0;
        }
        default:
            return true;
    }
}

}  // namespace lumin::trade_manager
