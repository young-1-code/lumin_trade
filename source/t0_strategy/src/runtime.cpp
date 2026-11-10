#include "lumin/t0_strategy/runtime.hpp"

#include <sstream>

#include "lumin/t0_strategy/wire_adapter.hpp"

namespace lumin::t0 {

void IntentSender::enqueue(const Intent& intent, const Config& config) {
    orders_.push_back(encode_child_order(intent, config));
}

std::vector<lumin::wire::ChildOrderMsg> IntentSender::drain_orders() {
    std::vector<lumin::wire::ChildOrderMsg> result;
    result.swap(orders_);
    return result;
}

void EventPump::push(Event event) { queue_.push_back(std::move(event)); }

bool EventPump::dispatch_one(const std::function<void(const Event&)>& handler) {
    if (queue_.empty()) return false;
    Event event = std::move(queue_.front());
    queue_.pop_front();
    handler(event);
    return true;
}

bool T0Runtime::add(std::unique_ptr<T0Instance> instance) {
    if (!instance || instance->config().t0_instance_id == 0) return false;
    const uint64_t id = instance->config().t0_instance_id;
    return instances_.emplace(id, std::move(instance)).second;
}

T0Instance* T0Runtime::find(uint64_t t0_instance_id) {
    const auto it = instances_.find(t0_instance_id);
    return it == instances_.end() ? nullptr : it->second.get();
}

bool T0Runtime::submit(Event event) {
    return find(event.t0_instance_id) != nullptr && (pump_.push(std::move(event)), true);
}

size_t T0Runtime::dispatch_all() {
    size_t count = 0;
    while (pump_.dispatch_one([this](const Event& event) { handle(event); })) ++count;
    return count;
}

void T0Runtime::handle(const Event& event) {
    T0Instance* instance = find(event.t0_instance_id);
    if (instance == nullptr) return;
    switch (event.type) {
        case EventType::Market: instance->on_market(event.market, event.now_ns); break;
        case EventType::Signal: instance->on_signal(event.signal); break;
        case EventType::Availability: instance->on_availability(event.availability); break;
        case EventType::ExecutionReport: instance->on_execution_report(event.report); break;
        case EventType::Timer: break;
    }
}

size_t T0Runtime::decide_all(int64_t now_ns) {
    size_t count = 0;
    for (auto& pair : instances_) {
        for (const Intent& intent : pair.second->decide(now_ns)) {
            sender_.enqueue(intent, pair.second->config());
            ++count;
        }
    }
    return count;
}

std::vector<lumin::wire::ChildOrderMsg> T0Runtime::drain_orders() { return sender_.drain_orders(); }

bool Journal::append(uint64_t t0_instance_id, const std::string& event, int64_t ts_ns) {
    std::ofstream output(path_, std::ios::app);
    if (!output) return false;
    output << t0_instance_id << '\t' << ts_ns << '\t' << event << '\n';
    output.flush();
    return static_cast<bool>(output);
}

bool Journal::replay(const std::function<void(uint64_t, const std::string&, int64_t)>& handler) const {
    std::ifstream input(path_);
    if (!input) return false;
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream stream(line);
        uint64_t id = 0;
        int64_t ts = 0;
        std::string event;
        if (!(stream >> id >> ts >> event)) return false;
        handler(id, event, ts);
    }
    return true;
}

}  // namespace lumin::t0
