#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>

#include "comm/wire/engine_gateway_msgs.h"

namespace lumin::gw {

// Small synchronous reservation ledger used by the MVP gateway.  The real
// account service can replace this class later; keeping the accounting at the
// wire boundary gives the strategy process the same reserve/release contract
// in tests and in the process smoke.
class ReservationLedger final {
 public:
    static constexpr uint32_t kErrInvalid = 38001;
    static constexpr uint32_t kErrInsufficient = 38002;
    static constexpr uint32_t kErrUnknown = 38003;
    static constexpr uint32_t kErrOverflow = 38004;

    struct Limits {
        int64_t amount = std::numeric_limits<int64_t>::max() / 4;
        int64_t qty = std::numeric_limits<int64_t>::max() / 4;
    };

    void set_limits(uint64_t parent_id, uint8_t kind, Limits limits)
    {
        limits_[key(parent_id, kind)] = limits;
    }

    int apply(const wire::ResvRequest& request, wire::ResvEvent& event)
    {
        event = wire::ResvEvent{};
        event.parent_id = request.parent_id;
        event.kind = request.kind;
        event.request_id = request.request_id;
        event.ts_ns = request.ts_ns;

        if (request.parent_id == 0 || request.request_id == 0 || request.kind > 3 ||
            (request.kind == 0 && request.op != 3) || request.op < 1 || request.op > 3) {
            return reject(event, kErrInvalid);
        }
        const auto request_key = request_key_of(request.parent_id, request.kind, request.request_id);
        const auto previous = requests_.find(request_key);
        if (previous != requests_.end()) {
            event = previous->second;
            return 0;
        }

        if (request.op == 1) {
            if (request.kind == 2) {
                if (request.qty <= 0) return reject_and_remember(request_key, event, kErrInvalid);
                auto& state = states_[key(request.parent_id, request.kind)];
                const auto limit = limits_[key(request.parent_id, request.kind)].qty;
                if (state.qty > limit - request.qty) return reject_and_remember(request_key, event, kErrInsufficient);
                state.qty += request.qty;
                event.evt = 1;
                event.delta = request.qty;
                event.balance = state.qty;
            } else {
                if (request.amount <= 0) return reject_and_remember(request_key, event, kErrInvalid);
                auto& state = states_[key(request.parent_id, request.kind)];
                const auto limit = limits_[key(request.parent_id, request.kind)].amount;
                if (state.amount > limit - request.amount) return reject_and_remember(request_key, event, kErrInsufficient);
                state.amount += request.amount;
                event.evt = 1;
                event.delta = request.amount;
                event.balance = state.amount;
            }
        } else if (request.op == 2) {
            release_one(request.parent_id, request.kind, event);
        } else {
            release_all(request.parent_id, request.kind, event);
        }
        requests_[request_key] = event;
        return 0;
    }

    // Consume the portion backing a child order. request_id=0 is intentional:
    // consumption is an accounting event, while reserve/release requests are
    // the idempotent control operations.
    bool consume(uint64_t parent_id, uint8_t kind, int64_t qty, int64_t amount, wire::ResvEvent& event)
    {
        event = wire::ResvEvent{};
        event.parent_id = parent_id;
        event.kind = kind;
        event.evt = 2;
        const int64_t raw = kind == 2 ? qty : amount;
        if (parent_id == 0 || kind < 1 || kind > 3 || raw <= 0) {
            event.err_code = kErrInvalid;
            return false;
        }
        event.delta = -raw;
        event.ts_ns = 0;
        auto& state = states_[key(parent_id, kind)];
        const int64_t needed = raw;
        if (kind == 2 ? state.qty < needed : state.amount < needed) {
            event.err_code = kErrInsufficient;
            event.balance = kind == 2 ? state.qty : state.amount;
            return false;
        }
        if (kind == 2) state.qty -= needed;
        else state.amount -= needed;
        event.balance = kind == 2 ? state.qty : state.amount;
        return true;
    }

    bool release_consumed(uint64_t parent_id, uint8_t kind, int64_t qty, int64_t amount,
                          wire::ResvEvent& event)
    {
        event = wire::ResvEvent{};
        event.parent_id = parent_id;
        event.kind = kind;
        event.evt = 3;
        event.delta = kind == 2 ? qty : amount;
        auto& state = states_[key(parent_id, kind)];
        if (parent_id == 0 || kind < 1 || kind > 3 || event.delta <= 0) {
            event.err_code = kErrInvalid;
            return false;
        }
        const auto limit = limits_[key(parent_id, kind)];
        if (kind == 2) {
            if (state.qty > limit.qty - event.delta) {
                event.err_code = kErrOverflow;
                event.balance = state.qty;
                return false;
            }
            state.qty += event.delta;
        } else {
            if (state.amount > limit.amount - event.delta) {
                event.err_code = kErrOverflow;
                event.balance = state.amount;
                return false;
            }
            state.amount += event.delta;
        }
        event.balance = kind == 2 ? state.qty : state.amount;
        return true;
    }

 private:
    struct State {
        int64_t qty{0};
        int64_t amount{0};
    };

    static uint64_t key(uint64_t parent_id, uint8_t kind)
    {
        return (parent_id << 3U) ^ static_cast<uint64_t>(kind);
    }

    static int reject(wire::ResvEvent& event, uint32_t error)
    {
        event.err_code = error;
        event.evt = 0;
        event.delta = 0;
        event.balance = 0;
        return 0;
    }

    int reject_and_remember(const std::string& request_key, wire::ResvEvent& event, uint32_t error)
    {
        reject(event, error);
        requests_[request_key] = event;
        return 0;
    }

    static std::string request_key_of(uint64_t parent_id, uint8_t kind, uint64_t request_id)
    {
        return std::to_string(parent_id) + ":" + std::to_string(kind) + ":" + std::to_string(request_id);
    }

    void release_one(uint64_t parent_id, uint8_t kind, wire::ResvEvent& event)
    {
        const auto state_key = key(parent_id, kind);
        auto& state = states_[state_key];
        event.evt = 3;
        if (kind == 2) {
            event.delta = -state.qty;
            state.qty = 0;
            event.balance = 0;
        } else {
            event.delta = -state.amount;
            state.amount = 0;
            event.balance = 0;
        }
    }

    void release_all(uint64_t parent_id, uint8_t kind, wire::ResvEvent& event)
    {
        if (kind >= 1 && kind <= 3) {
            release_one(parent_id, kind, event);
            event.evt = 4;
            return;
        }
        event.kind = 0;
        event.evt = 4;
        event.delta = 0;
        event.balance = 0;
        for (uint8_t item = 1; item <= 3; ++item) {
            auto& state = states_[key(parent_id, item)];
            if (item == 2) {
                event.delta -= state.qty;
                state.qty = 0;
            } else {
                event.delta -= state.amount;
                state.amount = 0;
            }
        }
    }

    std::unordered_map<uint64_t, Limits> limits_;
    std::unordered_map<uint64_t, State> states_;
    std::unordered_map<std::string, wire::ResvEvent> requests_;
};

}  // namespace lumin::gw
