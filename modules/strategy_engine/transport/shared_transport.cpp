#include "strategy_engine/transport/shared_transport.hpp"

#include <cstring>

#include "comm/id_registry.h"
#include "comm/wire/engine_gateway_msgs.h"
#include "comm/wire/md_msgs.h"
#include "comm/wire/trade_manager_msgs.h"

namespace lumin::strategy {

SharedTransport::SharedTransport(Config config) : config_(std::move(config)) {}

int SharedTransport::init(std::string* error)
{
    if (initialized_) {
        if (error != nullptr) *error = "shared transport already initialized";
        return 1;
    }
    const std::string engine_topic = std::string(lumin::gw::kTopicEngEvt) + config_.topic_suffix;
    const std::string reports_topic = std::string(lumin::gw::kTopicGwReports) + config_.topic_suffix;
    const std::string manager_topic = std::string(lumin::gw::kTopicTmStrategyCmd) + config_.topic_suffix;
    const std::string market_topic = std::string(lumin::gw::kTopicMdSnapshot) + config_.topic_suffix;

    engine_.set_src_id(lumin::comm::kSrcEngine);
    if (engine_.create_or_recover(lumin::gw::kCapEngEvt, engine_topic, MemoryType::Shared, config_.timing) != 0) {
        if (error != nullptr) *error = "cannot create engine event channel: " + engine_topic;
        return 1;
    }
    if (reports_.subscribe_retry(reports_topic, lumin::gw::PopMode::kCopy, config_.timing) != 0) {
        if (error != nullptr) *error = "cannot subscribe gateway reports: " + reports_topic;
        return 1;
    }
    if (manager_commands_.subscribe_retry(manager_topic, lumin::gw::PopMode::kCopy, config_.timing) != 0) {
        if (error != nullptr) *error = "cannot subscribe trade-manager strategy commands: " + manager_topic;
        return 1;
    }
    if (market_.subscribe_retry(market_topic, lumin::gw::PopMode::kPopLock, config_.timing) != 0) {
        if (error != nullptr) *error = "cannot subscribe market data: " + market_topic;
        return 1;
    }
    initialized_ = true;
    return 0;
}

bool SharedTransport::poll(Input& input)
{
    if (closed_ || !initialized_) return false;
    if (engine_.send_heartbeat_if_due(get_ns_monotonic()) != 0) {
        fail("engine event heartbeat failed");
        return false;
    }
    // Alternate channels so a busy report stream cannot starve manager commands
    // or market data.
    if (poll_reports_first_) {
        if (poll_reports(input)) return true;
        if (poll_manager_commands(input)) return true;
        if (poll_market(input)) return true;
    } else {
        if (poll_market(input)) return true;
        if (poll_manager_commands(input)) return true;
        if (poll_reports(input)) return true;
    }
    poll_reports_first_ = !poll_reports_first_;
    return false;
}

bool SharedTransport::poll_manager_commands(Input& input)
{
    lumin::gw::Frame frame{};
    const int result = manager_commands_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("trade-manager strategy command frame error: " + std::to_string(result));
    if (!decode_manager_command(frame, input)) return false;
    return true;
}

bool SharedTransport::poll_reports(Input& input)
{
    lumin::gw::Frame frame{};
    const int result = reports_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("gateway reports frame error: " + std::to_string(result));
    if (!decode_report(frame, input)) return false;
    return true;
}

bool SharedTransport::poll_market(Input& input)
{
    lumin::gw::Frame frame{};
    const int result = market_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("market data frame error: " + std::to_string(result));
    if (!decode_market(frame, input)) return false;
    return true;
}

bool SharedTransport::decode_report(const lumin::gw::Frame& frame, Input& input) const
{
    input = Input{};
    switch (static_cast<lumin::comm::MsgType>(frame.hdr.msg_type)) {
        case lumin::comm::MsgType::kEntityCtrl:
            if (frame.body_len != sizeof(lumin::wire::EntityCtrl)) return false;
            std::memcpy(&input.entity_control, frame.body, sizeof(input.entity_control));
            input.kind = InputKind::EntityControl;
            return true;
        case lumin::comm::MsgType::kExecReport:
            if (frame.body_len != sizeof(lumin::wire::ExecutionReport)) return false;
            std::memcpy(&input.report, frame.body, sizeof(input.report));
            input.kind = InputKind::ExecutionReport;
            return true;
        case lumin::comm::MsgType::kResvEvent:
            if (frame.body_len != sizeof(lumin::wire::ResvEvent)) return false;
            std::memcpy(&input.reservation, frame.body, sizeof(input.reservation));
            input.kind = InputKind::ReservationEvent;
            return true;
        case lumin::comm::MsgType::kResyncBegin:
        case lumin::comm::MsgType::kResyncEnd:
            if (frame.body_len != sizeof(lumin::wire::ResyncMark)) return false;
            std::memcpy(&input.resync, frame.body, sizeof(input.resync));
            input.kind = static_cast<lumin::comm::MsgType>(frame.hdr.msg_type) ==
                                 lumin::comm::MsgType::kResyncBegin
                             ? InputKind::ResyncBegin
                             : InputKind::ResyncEnd;
            return true;
        default:
            // Heartbeats and terminal commands are handled by the channel/
            // session layer; unknown frames are ignored by the MVP decoder.
            return false;
    }
}

bool SharedTransport::decode_manager_command(const lumin::gw::Frame& frame, Input& input) const
{
    if (static_cast<lumin::comm::MsgType>(frame.hdr.msg_type) != lumin::comm::MsgType::kTradeEntityCommand ||
        frame.body_len != sizeof(lumin::wire::TradeEntityCommand)) {
        return false;
    }
    lumin::wire::TradeEntityCommand command{};
    std::memcpy(&command, frame.body, sizeof(command));
    input = Input{};
    input.entity_control = command.control;
    input.kind = InputKind::EntityControl;
    return true;
}

bool SharedTransport::decode_market(const lumin::gw::Frame& frame, Input& input) const
{
    if (static_cast<lumin::comm::MsgType>(frame.hdr.msg_type) != lumin::comm::MsgType::kMdL1Snapshot ||
        frame.body_len != sizeof(lumin::wire::MdL1Snapshot)) {
        return false;
    }
    input = Input{};
    std::memcpy(&input.market, frame.body, sizeof(input.market));
    input.kind = InputKind::Market;
    return true;
}

bool SharedTransport::publish(const Output& output)
{
    if (closed_ || !initialized_) return false;
    switch (output.kind) {
        case OutputKind::ChildOrder:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kChildOrder), lumin::comm::kSrcEngine,
                                &output.child_order, sizeof(output.child_order)) == 0;
        case OutputKind::ChildCancel:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kChildCancel), lumin::comm::kSrcEngine,
                                &output.child_cancel, sizeof(output.child_cancel)) == 0;
        case OutputKind::CtrlAck:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kCtrlAck), lumin::comm::kSrcEngine,
                                &output.ctrl_ack, sizeof(output.ctrl_ack)) == 0;
        case OutputKind::ReservationRequest:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kResvRequest), lumin::comm::kSrcEngine,
                                &output.reservation_request, sizeof(output.reservation_request)) == 0;
        case OutputKind::ParentState:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kParentState), lumin::comm::kSrcEngine,
                                &output.parent_state, sizeof(output.parent_state)) == 0;
        case OutputKind::Progress:
            return engine_.push(static_cast<uint16_t>(lumin::comm::MsgType::kProgressSnapshot), lumin::comm::kSrcEngine,
                                &output.progress, sizeof(output.progress)) == 0;
    }
    return false;
}

bool SharedTransport::fail(const std::string& message)
{
    error_ = message;
    closed_ = true;
    return false;
}

}  // namespace lumin::strategy
