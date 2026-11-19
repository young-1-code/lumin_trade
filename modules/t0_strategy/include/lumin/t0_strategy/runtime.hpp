#pragma once

#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "lumin/t0_strategy/t0_instance.hpp"

namespace lumin::t0 {

enum class EventType : uint8_t {
    Market,
    Signal,
    Availability,
    ExecutionReport,
    ReservationEvent,
    EntityControl,
    Timer,
};

struct Event {
    uint64_t t0_instance_id{0};
    EventType type{EventType::Timer};
    int64_t now_ns{0};
    Market market{};
    Signal signal{};
    Availability availability{};
    lumin::wire::ExecutionReport report{};
    lumin::wire::ResvEvent reservation{};
    lumin::wire::EntityCtrl control{};
};

class IntentSender final {
public:
    void enqueue(const Intent& intent, const Config& config);
    std::vector<lumin::wire::ChildOrderMsg> drain_orders();
    size_t size() const { return orders_.size(); }

private:
    std::vector<lumin::wire::ChildOrderMsg> orders_;
};

class EventPump final {
public:
    void push(Event event);
    bool dispatch_one(const std::function<void(const Event&)>& handler);
    size_t size() const { return queue_.size(); }

private:
    std::deque<Event> queue_;
};

class T0Runtime final {
public:
    bool add(std::unique_ptr<T0Instance> instance);
    T0Instance* find(uint64_t t0_instance_id);
    bool submit(Event event);
    bool create(std::unique_ptr<T0Instance> instance);
    size_t dispatch_all();
    size_t decide_all(int64_t now_ns);
    std::vector<lumin::wire::ChildOrderMsg> drain_orders();
    EventPump& pump() { return pump_; }
    const EventPump& pump() const { return pump_; }

private:
    void handle(const Event& event);
    std::unordered_map<uint64_t, std::unique_ptr<T0Instance>> instances_;
    EventPump pump_;
    IntentSender sender_;
};

class Journal final {
public:
    explicit Journal(std::string path) : path_(std::move(path)) {}
    bool append(uint64_t t0_instance_id, const std::string& event, int64_t ts_ns);
    bool replay(const std::function<void(uint64_t, const std::string&, int64_t)>& handler) const;

private:
    std::string path_;
};

}  // namespace lumin::t0
