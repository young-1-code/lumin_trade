#include "lumin/t0_strategy/shared_transport.hpp"

#include <cstring>

#include "comm/id_registry.h"
#include "comm/wire/md_msgs.h"
#include "comm/wire/trade_manager_msgs.h"

namespace lumin::t0 {
namespace {
std::string text(const char* value, size_t size) { return std::string(value, strnlen(value, size)); }
}

int SharedTransport::init(std::string* error) {
    if (initialized_) return fail("shared transport already initialized") ? 0 : 1;
    const std::string suffix = config_.topic_suffix;
    const std::string command_topic = std::string(gw::kTopicTmT0Cmd) + suffix;
    const std::string report_topic = std::string(gw::kTopicGwReports) + suffix;
    const std::string market_topic = std::string(gw::kTopicMdSnapshot) + suffix;
    const std::string signal_topic = std::string(gw::kTopicMdSignal) + suffix;
    engine_.set_src_id(comm::kSrcEngine);
    if (engine_.create_or_recover(gw::kCapT0Evt, std::string(gw::kTopicT0Evt) + suffix,
                                  MemoryType::Shared, config_.timing) != 0) {
        if (error) *error = "cannot create engine event channel";
        return 1;
    }
    if (commands_.subscribe_retry(command_topic, gw::PopMode::kCopy, config_.timing) != 0 ||
        reports_.subscribe_retry(report_topic, gw::PopMode::kCopy, config_.timing) != 0 ||
        market_.subscribe_retry(market_topic, gw::PopMode::kCopy, config_.timing) != 0 ||
        signals_.subscribe_retry(signal_topic, gw::PopMode::kCopy, config_.timing) != 0) {
        if (error) *error = "cannot subscribe T0 byte_channel input";
        return 1;
    }
    initialized_ = true;
    return 0;
}

bool SharedTransport::poll(Event& event) {
    if (closed_ || !initialized_) return false;
    if (engine_.send_heartbeat_if_due(get_ns_monotonic()) != 0) return fail("engine heartbeat failed");
    bool ok = false;
    if (command_first_) ok = poll_command(event) || poll_report(event) || poll_market(event) || poll_signal(event);
    else ok = poll_market(event) || poll_signal(event) || poll_report(event) || poll_command(event);
    command_first_ = !command_first_;
    return ok;
}

bool SharedTransport::poll_command(Event& event) {
    gw::Frame frame{};
    const int result = commands_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("T0 command frame error");
    if (static_cast<comm::MsgType>(frame.hdr.msg_type) != comm::MsgType::kTradeEntityCommand ||
        frame.body_len != sizeof(wire::TradeEntityCommand)) return false;
    wire::TradeEntityCommand command{};
    std::memcpy(&command, frame.body, sizeof(command));
    event = Event{};
    event.t0_instance_id = command.control.entity_id;
    event.type = EventType::EntityControl;
    event.control = command.control;
    return true;
}

bool SharedTransport::poll_report(Event& event) {
    gw::Frame frame{};
    const int result = reports_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("T0 gateway report frame error");
    event = Event{};
    const auto type = static_cast<comm::MsgType>(frame.hdr.msg_type);
    if (type == comm::MsgType::kResyncBegin || type == comm::MsgType::kResyncEnd) {
        if (frame.body_len != sizeof(wire::ResyncMark)) return fail("invalid T0 RESYNC marker");
        std::memcpy(&event.resync, frame.body, sizeof(event.resync));
        event.type = type == comm::MsgType::kResyncBegin ? EventType::ResyncBegin : EventType::ResyncEnd;
        return true;
    }
    if (static_cast<comm::MsgType>(frame.hdr.msg_type) == comm::MsgType::kExecReport &&
        frame.body_len == sizeof(wire::ExecutionReport)) {
        std::memcpy(&event.report, frame.body, sizeof(event.report));
        event.t0_instance_id = event.report.parent_id;
        event.type = EventType::ExecutionReport;
        // RESYNC_END counts every report sent on this shared stream, including
        // ordinary orders and other strategies. The process counts first and
        // the runtime then filters records by the local instance id.
        return true;
    }
    if (static_cast<comm::MsgType>(frame.hdr.msg_type) == comm::MsgType::kResvEvent &&
        frame.body_len == sizeof(wire::ResvEvent)) {
        std::memcpy(&event.reservation, frame.body, sizeof(event.reservation));
        event.t0_instance_id = event.reservation.parent_id;
        event.type = EventType::ReservationEvent;
        return true;
    }
    return false;
}

bool SharedTransport::poll_market(Event& event) {
    gw::Frame frame{};
    const int result = market_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("T0 market frame error");
    if (static_cast<comm::MsgType>(frame.hdr.msg_type) != comm::MsgType::kMdL1Snapshot ||
        frame.body_len != sizeof(wire::MdL1Snapshot)) return false;
    wire::MdL1Snapshot snapshot{};
    std::memcpy(&snapshot, frame.body, sizeof(snapshot));
    event = Event{};
    event.type = EventType::Market;
    event.market.symbol = text(snapshot.symbol, sizeof(snapshot.symbol));
    event.market.md_seq = snapshot.md_seq;
    event.market.ts_ns = snapshot.ts_ns;
    event.market.recv_ts_ns = snapshot.recv_ts_ns;
    event.market.last_e4 = snapshot.last;
    event.now_ns = snapshot.recv_ts_ns;
    return true;
}

bool SharedTransport::poll_signal(Event& event) {
    gw::Frame frame{};
    const int result = signals_.pop_frame(frame);
    if (result == channel_status::kWouldBlock) return false;
    if (result != 0) return fail("T0 signal frame error");
    if (static_cast<comm::MsgType>(frame.hdr.msg_type) != comm::MsgType::kMdSignal ||
        frame.body_len != sizeof(wire::MdSignal)) return false;
    wire::MdSignal signal{};
    std::memcpy(&signal, frame.body, sizeof(signal));
    event = Event{};
    event.type = EventType::Signal;
    event.signal.symbol = text(signal.symbol, sizeof(signal.symbol));
    event.signal.ts_ns = signal.ts_ns;
    event.signal.direction = signal.direction;
    event.signal.confidence_ppm = signal.confidence_ppm;
    event.signal.score = signal.score;
    event.signal.model_version = text(signal.model_version, sizeof(signal.model_version));
    std::memcpy(event.signal.signal_id.data(), signal.signal_id, event.signal.signal_id.size());
    return true;
}

bool SharedTransport::push(uint16_t type, const void* body, uint16_t size) {
    return !closed_ && initialized_ && engine_.push(type, comm::kSrcEngine, body, size) == 0;
}
bool SharedTransport::publish(const wire::ChildOrderMsg& order) {
    return push(static_cast<uint16_t>(comm::MsgType::kChildOrder), &order, sizeof(order));
}
bool SharedTransport::publish_cancel(const wire::ChildCancelMsg& cancel) {
    return push(static_cast<uint16_t>(comm::MsgType::kChildCancel), &cancel, sizeof(cancel));
}
bool SharedTransport::publish_ack(const wire::CtrlAck& ack) {
    return push(static_cast<uint16_t>(comm::MsgType::kCtrlAck), &ack, sizeof(ack));
}
bool SharedTransport::publish_reservation(const wire::ResvRequest& request) {
    return push(static_cast<uint16_t>(comm::MsgType::kResvRequest), &request, sizeof(request));
}
bool SharedTransport::publish_t0_event(const wire::T0EventMsg& event) {
    return push(static_cast<uint16_t>(comm::MsgType::kT0Event), &event, sizeof(event));
}
bool SharedTransport::fail(const std::string& message) { error_ = message; closed_ = true; return false; }

}  // namespace lumin::t0
