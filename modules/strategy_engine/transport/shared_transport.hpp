#pragma once

#include <string>
#include <utility>

#include "gateway/common/frame_publisher.h"
#include "gateway/common/frame_subscriber.h"
#include "strategy_engine/runtime/process.hpp"

namespace lumin::strategy {

// Shared-memory transport for the first process-level MVP. It owns the
// engine-event producer and subscribes to gateway reports plus market data.
// The StrategyProcess remains transport-agnostic; this adapter only maps wire
// message types to Input/Output values.
class SharedTransport final : public IProcessTransport {
public:
    struct Config {
        std::string topic_suffix;
        lumin::gw::Timing timing{};
    };

    SharedTransport() = default;
    explicit SharedTransport(Config config);

    int init(std::string* error = nullptr);
    bool poll(Input& input) override;
    bool publish(const Output& output) override;
    bool closed() const override { return closed_; }
    const std::string& error() const { return error_; }

private:
    bool poll_reports(Input& input);
    bool poll_manager_commands(Input& input);
    bool poll_market(Input& input);
    bool decode_report(const lumin::gw::Frame& frame, Input& input) const;
    bool decode_manager_command(const lumin::gw::Frame& frame, Input& input) const;
    bool decode_market(const lumin::gw::Frame& frame, Input& input) const;
    bool fail(const std::string& message);

    Config config_{};
    std::string error_;
    bool closed_{false};
    bool initialized_{false};
    bool poll_reports_first_{true};
    lumin::gw::FrameSubscriber<Subscriber> reports_;
    lumin::gw::FrameSubscriber<SpscSubscriber> manager_commands_;
    lumin::gw::FrameSubscriber<Subscriber> market_;
    // Engine events are consumed by trade_gateway and trade-manager.
    lumin::gw::FramePublisher<Pulisher, Subscriber> engine_;
};

}  // namespace lumin::strategy
