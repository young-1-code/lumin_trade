#include "lumin/t0_strategy/process.hpp"

#include <chrono>
#include <thread>

namespace lumin::t0 {

size_t T0Process::run_once(int64_t now_ns) {
    if (transport_) {
        Event event;
        size_t polled = 0;
        while (polled < 1024 && transport_->poll(event)) {
            runtime_.submit(std::move(event));
            event = Event{};
            ++polled;
        }
    }
    const size_t events = runtime_.dispatch_all();
    runtime_.decide_all(now_ns);
    if (transport_) {
        for (const auto& order : runtime_.drain_orders()) {
            if (transport_->publish(order)) ++published_orders_;
        }
    }
    return events;
}

int T0Process::run() {
    while (!stopping()) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
        run_once(now_ns);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return 0;
}

}  // namespace lumin::t0
