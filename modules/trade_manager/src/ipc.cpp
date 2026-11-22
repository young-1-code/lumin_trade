#include "lumin/trade_manager/ipc.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::trade_manager {
namespace {

StreamCheckpoint frame_checkpoint(const char* stream_name, const gw::Frame& frame,
                                  const gw::FrameSubscriber<Subscriber>& subscriber)
{
    StreamCheckpoint checkpoint{};
    checkpoint.stream_name = stream_name;
    checkpoint.source_id = frame.hdr.src_id;
    checkpoint.boot_id = subscriber.boot_id();
    checkpoint.last_seq = frame.hdr.seq;
    checkpoint.holes = subscriber.holes();
    checkpoint.updated_ts_ns = frame.hdr.ts_ns;
    return checkpoint;
}

}  // namespace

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
    for (;;) {
        const int result = try_init(config);
        if (result == 0) return 0;
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max<int64_t>(config.timing.retry_ms, 1)));
    }
}

int IpcEventConsumer::try_init(const IpcConfig& config)
{
    if (initialized_) return kTmErrConflict;
    config_ = config;
    t0_enabled_ = config.enable_t0;
    engine_topic_ = std::string(gw::kTopicEngEvt) + config.topic_suffix;
    t0_topic_ = std::string(gw::kTopicT0Evt) + config.topic_suffix;
    gateway_topic_ = std::string(gw::kTopicGwReports) + config.topic_suffix;
    // A failed partial attempt must not leave one subscriber attached.  The
    // next supervisor retry starts from a clean subscription set.
    engine_subscriber_.unsubscribe();
    t0_subscriber_.unsubscribe();
    gateway_subscriber_.unsubscribe();
    if (engine_subscriber_.subscribe_once(engine_topic_, gw::PopMode::kCopy, config.timing) != 0) return kTmErrRepository;
    if (t0_enabled_ && t0_subscriber_.subscribe_once(t0_topic_, gw::PopMode::kCopy, config.timing) != 0) {
        engine_subscriber_.unsubscribe();
        return kTmErrRepository;
    }
    if (gateway_subscriber_.subscribe_once(gateway_topic_, gw::PopMode::kCopy, config.timing) != 0) {
        engine_subscriber_.unsubscribe();
        t0_subscriber_.unsubscribe();
        return kTmErrRepository;
    }
    initialized_ = true;
    stale_ = false;
    pending_frame_.reset();
    last_recovery_mono_ns_ = 0;
    return 0;
}

size_t IpcEventConsumer::poll(TradeProjector& projector, size_t max_frames)
{
    if (!initialized_ || max_frames == 0) return 0;
    const uint64_t now_mono_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                             std::chrono::steady_clock::now().time_since_epoch())
                                                             .count());
    size_t consumed = 0;
    while (consumed < max_frames) {
        gw::Frame frame{};
        StreamCheckpoint checkpoint{};
        int selected = -1;
        if (pending_frame_.has_value()) {
            selected = pending_frame_->stream;
            frame = pending_frame_->frame;
            checkpoint = pending_frame_->checkpoint;
        } else {
            const uint8_t start = next_stream_ % 3;
            for (uint8_t offset = 0; offset < 3; ++offset) {
                const uint8_t stream = static_cast<uint8_t>((start + offset) % 3);
                if (stream == 1 && !t0_enabled_) continue;
                int result = channel_status::kWouldBlock;
                if (stream == 0) result = engine_subscriber_.pop_frame(frame);
                else if (stream == 1) result = t0_subscriber_.pop_frame(frame);
                else result = gateway_subscriber_.pop_frame(frame);
                if (result == 0) {
                    selected = stream;
                    break;
                }
                if (result != channel_status::kWouldBlock) return consumed;
            }
        }
        if (selected < 0) {
            // Repository I/O may take longer than the silence threshold even
            // while a healthy producer queues frames. Drain those frames
            // before reconnecting: a new subscription starts at the current
            // stream position and cannot recover the discarded backlog.
            (void)recover_if_needed(now_mono_ns);
            return consumed;
        }
        if (!pending_frame_.has_value()) {
            if (selected == 0) checkpoint = frame_checkpoint("lumin.eng.evt", frame, engine_subscriber_);
            else if (selected == 1) checkpoint = frame_checkpoint("lumin.t0.evt", frame, t0_subscriber_);
            else checkpoint = frame_checkpoint("lumin.gw.reports", frame, gateway_subscriber_);
        }

        bool accepted = false;
        bool checkpointed = false;
        if (selected == 0) {
            accepted = consume_engine_frame(frame, projector);
            checkpointed = accepted && save_checkpoint(checkpoint, projector);
        } else if (selected == 1) {
            accepted = consume_engine_frame(frame, projector);
            checkpointed = accepted && save_checkpoint(checkpoint, projector);
        } else {
            accepted = consume_gateway_frame(frame, projector);
            checkpointed = accepted && save_checkpoint(checkpoint, projector);
        }
        if (!accepted || !checkpointed) {
            // pop_frame has no rollback operation. Keep the exact decoded
            // frame and stop here; the next poll retries the projection and
            // checkpoint before consuming another event.
            pending_frame_ = PendingFrame{selected, frame, checkpoint};
            stale_ = true;
            return consumed;
        }
        pending_frame_.reset();
        next_stream_ = static_cast<uint8_t>((selected + 1) % 3);
        ++consumed;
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
    // Do not combine these with short-circuiting ||: every subscriber must
    // consume its boot-change flag or a simultaneous restart can be missed.
    const bool engine_boot_changed = engine_subscriber_.take_boot_changed();
    const bool t0_boot_changed = t0_enabled_ && t0_subscriber_.take_boot_changed();
    const bool gateway_boot_changed = gateway_subscriber_.take_boot_changed();
    const bool boot_changed = engine_boot_changed || t0_boot_changed || gateway_boot_changed;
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

bool IpcEventConsumer::save_checkpoint(const StreamCheckpoint& checkpoint, TradeProjector& projector)
{
    const auto repository = projector.repository();
    if (repository == nullptr) return false;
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
        case comm::MsgType::kResvEvent: {
            // T0 emits reservation events on lumin.t0.evt; they use the
            // same frozen payload and must be projected just like strategy
            // reservations arriving on lumin.eng.evt or gateway reports.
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
