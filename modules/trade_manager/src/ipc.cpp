#include "lumin/trade_manager/ipc.h"

#include <cstring>

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::trade_manager {

IpcTransport::IpcTransport() = default;

IpcTransport::~IpcTransport() = default;

int IpcTransport::init(const IpcConfig& config)
{
    if (initialized_) return kTmErrConflict;
    const std::string gateway_topic = std::string(gw::kTopicTmGatewayCmd) + config.topic_suffix;
    const std::string strategy_topic = std::string(gw::kTopicTmStrategyCmd) + config.topic_suffix;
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
    return kTmErrUnsupported;
}

IpcEventConsumer::IpcEventConsumer() = default;

IpcEventConsumer::~IpcEventConsumer() = default;

int IpcEventConsumer::init(const IpcConfig& config)
{
    if (initialized_) return kTmErrConflict;
    const std::string engine_topic = std::string(gw::kTopicEngEvt) + config.topic_suffix;
    const std::string gateway_topic = std::string(gw::kTopicGwReports) + config.topic_suffix;
    if (engine_subscriber_.subscribe_retry(engine_topic, gw::PopMode::kCopy, config.timing) != 0) {
        return kTmErrRepository;
    }
    if (gateway_subscriber_.subscribe_retry(gateway_topic, gw::PopMode::kCopy, config.timing) != 0) {
        return kTmErrRepository;
    }
    initialized_ = true;
    return 0;
}

size_t IpcEventConsumer::poll(TradeProjector& projector, size_t max_frames)
{
    if (!initialized_ || max_frames == 0) return 0;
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
                        if (!consume_gateway_frame(frame, projector)) return consumed;
                    } else if (!consume_engine_frame(frame, projector)) {
                        return consumed;
                    }
                    ++consumed;
                    continue;
                }
            }
            break;
        }
        if (result != 0) break;
        const bool accepted = engine_turn ? consume_engine_frame(frame, projector)
                                          : consume_gateway_frame(frame, projector);
        engine_first_ = !engine_first_;
        ++consumed;
        if (!accepted) continue;
    }
    return consumed;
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
