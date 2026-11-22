#pragma once

#include <cstdint>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "lumin/t0_strategy/t0_instance.hpp"
#include "lumin/redis/redis_cache.hpp"

namespace lumin::t0 {

enum class EventType : uint8_t {
    Market,
    Signal,
    Availability,
    ExecutionReport,
    ReservationEvent,
    EntityControl,
    Timer,
    ResyncBegin,
    ResyncEnd,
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
    lumin::wire::ResyncMark resync{};
};

// Durable event encoding shared by the local WAL and the optional Redis mirror.
// The payload is hex encoded so each Journal record remains one newline-delimited
// token and a torn final write can be detected without parsing arbitrary text.
bool encode_event(const Event& event, std::string& encoded);
bool decode_event(std::string_view encoded, Event& event);

class IntentSender final {
public:
    void enqueue(const Intent& intent, const Config& config);
    std::vector<lumin::wire::ChildOrderMsg> drain_orders();
    // Put a drained batch back at the front when the process transport cannot
    // accept it. The caller can then fail closed and let its supervisor retry
    // without silently losing the generated child intents.
    void requeue_orders(std::vector<lumin::wire::ChildOrderMsg> orders);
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
    // Return live instances that consume a signal for the given symbol.
    std::vector<T0Instance*> instances_for_symbol(std::string_view symbol);
    std::vector<T0Instance*> instances();
    size_t dispatch_all();
    size_t decide_all(int64_t now_ns);
    std::vector<lumin::wire::ChildOrderMsg> drain_orders();
    void requeue_orders(std::vector<lumin::wire::ChildOrderMsg> orders);
    size_t pending_orders() const { return sender_.size(); }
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
    const std::string& path() const { return path_; }

private:
    std::string path_;
};

// Redis mirrors the complete WAL as one value. This keeps the recovery path
// deterministic while relying only on the common RedisCache abstraction.
class RedisJournal final {
public:
    RedisJournal(lumin::redis::RedisCache& cache, std::string key)
        : cache_(cache), key_(std::move(key)) {}
    bool append(uint64_t t0_instance_id, const std::string& event, int64_t ts_ns);
    bool replay(const std::function<void(uint64_t, const std::string&, int64_t)>& handler) const;

private:
    lumin::redis::RedisCache& cache_;
    std::string key_;
};

}  // namespace lumin::t0
