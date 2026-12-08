#pragma once

#include <string>
#include <utility>

#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "t0_strategy/runtime/process.hpp"

namespace lumin::t0 {

// Shared byte_channel adapter for the standalone T0 process.  T0 commands use
// their own SPSC stream; reports and market/signal feeds are read-only
// multi-subscriber streams shared with the algorithm engine and gateway.
class SharedTransport final : public IProcessTransport {
public:
    struct Config {
        std::string topic_suffix;
        lumin::gw::Timing timing{};
    };

    SharedTransport() = default;
    explicit SharedTransport(Config config) : config_(std::move(config)) {}
    int init(std::string* error = nullptr);
    bool poll(Event& event) override;
    bool publish(const lumin::wire::ChildOrderMsg& order) override;
    bool publish_cancel(const lumin::wire::ChildCancelMsg& cancel) override;
    bool publish_ack(const lumin::wire::CtrlAck& ack) override;
    bool publish_reservation(const lumin::wire::ResvRequest& request) override;
    bool publish_t0_event(const lumin::wire::T0EventMsg& event) override;
    bool closed() const override { return closed_; }
    const std::string& error() const { return error_; }

private:
    bool poll_command(Event& event);
    bool poll_report(Event& event);
    bool poll_market(Event& event);
    bool poll_signal(Event& event);
    bool fail(const std::string& message);
    bool push(uint16_t type, const void* body, uint16_t size);

    Config config_{};
    std::string error_;
    bool initialized_{false};
    bool closed_{false};
    bool command_first_{true};
    gw::FrameSubscriber<SpscSubscriber> commands_;
    gw::FrameSubscriber<Subscriber> reports_;
    gw::FrameSubscriber<Subscriber> market_;
    gw::FrameSubscriber<Subscriber> signals_;
    gw::FramePublisher<Pulisher, Subscriber> engine_;
};

}  // namespace lumin::t0
