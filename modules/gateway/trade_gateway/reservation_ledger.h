#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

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

    // Persisted representation used by trade_gateway when Redis is enabled.
    // The wire ResvEvent stream remains the audit source; this snapshot keeps
    // the in-memory idempotency and balances across a process restart.
    void set_persist_callback(std::function<void()> callback) { persist_callback_ = std::move(callback); }

    std::string serialize() const
    {
        Writer writer;
        writer.u32(kSnapshotMagic);
        writer.u32(static_cast<uint32_t>(limits_.size()));
        for (const auto& entry : limits_) {
            writer.u64(entry.first);
            writer.i64(entry.second.amount);
            writer.i64(entry.second.qty);
        }
        writer.u32(static_cast<uint32_t>(states_.size()));
        for (const auto& entry : states_) {
            writer.u64(entry.first);
            writer.i64(entry.second.amount);
            writer.i64(entry.second.qty);
        }
        writer.u32(static_cast<uint32_t>(requests_.size()));
        for (const auto& entry : requests_) {
            writer.string(entry.first);
            writer.bytes(&entry.second, sizeof(entry.second));
        }
        return std::move(writer).finish();
    }

    bool restore(std::string_view encoded)
    {
        Reader reader(encoded);
        uint32_t magic = 0;
        uint32_t count = 0;
        if (!reader.u32(magic) || magic != kSnapshotMagic || !reader.u32(count) || count > kMaxEntries) return false;
        std::unordered_map<uint64_t, Limits> limits;
        limits.reserve(count);
        for (uint32_t i = 0; i != count; ++i) {
            uint64_t key = 0;
            Limits value{};
            if (!reader.u64(key) || !reader.i64(value.amount) || !reader.i64(value.qty) ||
                !limits.emplace(key, value).second)
                return false;
        }
        if (!reader.u32(count) || count > kMaxEntries) return false;
        std::unordered_map<uint64_t, State> states;
        states.reserve(count);
        for (uint32_t i = 0; i != count; ++i) {
            uint64_t key = 0;
            State value{};
            if (!reader.u64(key) || !reader.i64(value.amount) || !reader.i64(value.qty) ||
                !states.emplace(key, value).second)
                return false;
        }
        if (!reader.u32(count) || count > kMaxEntries) return false;
        std::unordered_map<std::string, wire::ResvEvent> requests;
        requests.reserve(count);
        for (uint32_t i = 0; i != count; ++i) {
            std::string key;
            wire::ResvEvent value{};
            if (!reader.string(key) || key.empty() || !reader.bytes(&value, sizeof(value)) ||
                !requests.emplace(std::move(key), value).second)
                return false;
        }
        if (!reader.done()) return false;
        limits_ = std::move(limits);
        states_ = std::move(states);
        requests_ = std::move(requests);
        return true;
    }

    void set_limits(uint64_t parent_id, uint8_t kind, Limits limits)
    {
        limits_[key(parent_id, kind)] = limits;
        persist();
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
        persist();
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
        persist();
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
        persist();
        return true;
    }

 private:
    static constexpr uint32_t kSnapshotMagic = 0x4c525631;  // LRV1
    static constexpr uint32_t kMaxEntries = 1'000'000;

    class Writer {
     public:
        void u8(uint8_t value) { data_.push_back(static_cast<char>(value)); }
        void u32(uint32_t value) { for (unsigned i = 0; i != 4; ++i) u8(static_cast<uint8_t>(value >> (i * 8))); }
        void u64(uint64_t value) { for (unsigned i = 0; i != 8; ++i) u8(static_cast<uint8_t>(value >> (i * 8))); }
        void i64(int64_t value) { uint64_t encoded = 0; std::memcpy(&encoded, &value, sizeof(value)); u64(encoded); }
        void string(std::string_view value) { u32(static_cast<uint32_t>(value.size())); data_.append(value.data(), value.size()); }
        void bytes(const void* data, size_t size) { data_.append(static_cast<const char*>(data), size); }
        std::string finish() && { return std::move(data_); }
     private:
        std::string data_;
    };

    class Reader {
     public:
        explicit Reader(std::string_view data) : data_(data) {}
        bool u8(uint8_t& value) { if (remaining() < 1) return false; value = static_cast<uint8_t>(data_[offset_++]); return true; }
        bool u32(uint32_t& value) { if (remaining() < 4) return false; value = 0; for (unsigned i = 0; i != 4; ++i) value |= static_cast<uint32_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8); return true; }
        bool u64(uint64_t& value) { if (remaining() < 8) return false; value = 0; for (unsigned i = 0; i != 8; ++i) value |= static_cast<uint64_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8); return true; }
        bool i64(int64_t& value) { uint64_t encoded = 0; if (!u64(encoded)) return false; std::memcpy(&value, &encoded, sizeof(value)); return true; }
        bool string(std::string& value) { uint32_t size = 0; if (!u32(size) || size > kMaxString || remaining() < size) return false; value.assign(data_.data() + offset_, size); offset_ += size; return true; }
        bool bytes(void* dst, size_t size) { if (remaining() < size) return false; std::memcpy(dst, data_.data() + offset_, size); offset_ += size; return true; }
        bool done() const { return offset_ == data_.size(); }
     private:
        size_t remaining() const { return data_.size() - offset_; }
        static constexpr uint32_t kMaxString = 4 * 1024 * 1024;
        std::string_view data_;
        size_t offset_{0};
    };

    void persist() const
    {
        if (persist_callback_) persist_callback_();
    }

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
        persist();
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
    std::function<void()> persist_callback_;
};

}  // namespace lumin::gw
