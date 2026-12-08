#include "strategy_engine/state/state_store.hpp"

#include <cstring>
#include <limits>
#include <string_view>
#include <unordered_set>

namespace lumin::strategy {
namespace {

constexpr uint32_t kMagic = 0x4c535331;  // LSS1
constexpr uint32_t kMaxEntries = 1'000'000;
constexpr uint32_t kMaxPending = 1'000'000;
constexpr uint32_t kMaxOutbox = 1'000'000;
constexpr uint32_t kMaxString = 4096;
constexpr uint32_t kMaxOutputPayload = 64 * 1024;

class Writer {
 public:
    void u8(uint8_t value) { data_.push_back(static_cast<char>(value)); }
    void u32(uint32_t value)
    {
        for (unsigned i = 0; i != 4; ++i) u8(static_cast<uint8_t>(value >> (i * 8)));
    }
    void u64(uint64_t value)
    {
        for (unsigned i = 0; i != 8; ++i) u8(static_cast<uint8_t>(value >> (i * 8)));
    }
    void i64(int64_t value)
    {
        uint64_t encoded = 0;
        std::memcpy(&encoded, &value, sizeof(encoded));
        u64(encoded);
    }
    void string(std::string_view value)
    {
        u32(static_cast<uint32_t>(value.size()));
        data_.append(value.data(), value.size());
    }
    std::string finish() && { return std::move(data_); }

 private:
    std::string data_;
};

class Reader {
 public:
    explicit Reader(std::string_view data) : data_(data) {}

    bool u8(uint8_t& value)
    {
        if (remaining() < 1) return false;
        value = static_cast<uint8_t>(data_[offset_++]);
        return true;
    }
    bool u32(uint32_t& value)
    {
        if (remaining() < 4) return false;
        value = 0;
        for (unsigned i = 0; i != 4; ++i) {
            value |= static_cast<uint32_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8);
        }
        return true;
    }
    bool u64(uint64_t& value)
    {
        if (remaining() < 8) return false;
        value = 0;
        for (unsigned i = 0; i != 8; ++i) {
            value |= static_cast<uint64_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8);
        }
        return true;
    }
    bool i64(int64_t& value)
    {
        uint64_t encoded = 0;
        if (!u64(encoded)) return false;
        std::memcpy(&value, &encoded, sizeof(value));
        return true;
    }
    bool string(std::string& value)
    {
        uint32_t size = 0;
        if (!u32(size) || size > kMaxString || remaining() < size) return false;
        value.assign(data_.data() + offset_, size);
        offset_ += size;
        return true;
    }
    bool done() const { return offset_ == data_.size(); }

 private:
    size_t remaining() const { return data_.size() - offset_; }
    std::string_view data_;
    size_t offset_{0};
};

void encode_config(Writer& writer, const Config& config)
{
    writer.u64(config.parent_id);
    writer.u32(config.acct_id);
    writer.u32(config.prod_id);
    writer.string(config.symbol);
    writer.u8(config.side);
    writer.u8(static_cast<uint8_t>(config.algo));
    writer.i64(config.total_qty);
    writer.i64(config.price_lo);
    writer.i64(config.price_hi);
    writer.i64(config.time_start_ns);
    writer.i64(config.time_end_ns);
    writer.i64(config.slice_interval_ns);
    writer.u32(config.price_protect_ppm);
    writer.u32(config.max_orders_per_slice);
    writer.u32(config.jitter_ppm);
    writer.u32(config.participation_ppm);
    writer.u32(config.depth_cap_ppm);
}

bool decode_config(Reader& reader, Config& config)
{
    uint8_t algo = 0;
    if (!reader.u64(config.parent_id) || !reader.u32(config.acct_id) || !reader.u32(config.prod_id) ||
        !reader.string(config.symbol) || !reader.u8(config.side) || !reader.u8(algo) ||
        !reader.i64(config.total_qty) || !reader.i64(config.price_lo) || !reader.i64(config.price_hi) ||
        !reader.i64(config.time_start_ns) || !reader.i64(config.time_end_ns) ||
        !reader.i64(config.slice_interval_ns) || !reader.u32(config.price_protect_ppm) ||
        !reader.u32(config.max_orders_per_slice) || !reader.u32(config.jitter_ppm) ||
        !reader.u32(config.participation_ppm) || !reader.u32(config.depth_cap_ppm))
        return false;
    if (!is_valid_algo(static_cast<AlgoKind>(algo))) return false;
    config.algo = static_cast<AlgoKind>(algo);
    return true;
}

void encode_market(Writer& writer, const MarketData& market)
{
    writer.string(market.symbol);
    writer.i64(market.ts_ns);
    writer.i64(market.last_e4);
    writer.i64(market.total_volume);
    writer.i64(market.bid_depth);
    writer.i64(market.ask_depth);
}

bool decode_market(Reader& reader, MarketData& market)
{
    return reader.string(market.symbol) && reader.i64(market.ts_ns) && reader.i64(market.last_e4) &&
           reader.i64(market.total_volume) && reader.i64(market.bid_depth) && reader.i64(market.ask_depth);
}

bool valid_status(uint8_t value)
{
    return value <= static_cast<uint8_t>(ParentStatus::Rejected);
}

bool valid_output(const StrategySnapshot::PendingOutput& output)
{
    if (output.kind > static_cast<uint8_t>(OutputKind::ReservationRequest) ||
        output.payload.size() > kMaxOutputPayload)
        return false;
    const auto expected_size = [kind = static_cast<OutputKind>(output.kind)]() -> size_t {
        switch (kind) {
            case OutputKind::ChildOrder: return sizeof(lumin::wire::ChildOrderMsg);
            case OutputKind::ChildCancel: return sizeof(lumin::wire::ChildCancelMsg);
            case OutputKind::ParentState: return sizeof(lumin::wire::ParentStateMsg);
            case OutputKind::Progress: return sizeof(lumin::wire::ProgressSnapshotMsg);
            case OutputKind::CtrlAck: return sizeof(lumin::wire::CtrlAck);
            case OutputKind::ReservationRequest: return sizeof(lumin::wire::ResvRequest);
        }
        return 0;
    }();
    return output.payload.size() == expected_size;
}

bool valid_snapshot_header(const StrategySnapshot& snapshot)
{
    return (snapshot.version == StrategySnapshot::kLegacyVersion || snapshot.version == StrategySnapshot::kVersion) &&
           snapshot.config.parent_id != 0 &&
           is_valid_algo(snapshot.config.algo) &&
           snapshot.next_client_order_seq != 0 && snapshot.next_client_order_id != 0 &&
           snapshot.filled_qty >= 0 &&
           snapshot.pov_last_volume >= 0;
}

}  // namespace

std::string encode_strategy_snapshot(const StrategySnapshot& snapshot)
{
    if (!valid_snapshot_header(snapshot) || snapshot.pending.size() > kMaxPending ||
        snapshot.processed_reports.size() > kMaxEntries || snapshot.outbox.size() > kMaxOutbox ||
        !valid_status(static_cast<uint8_t>(snapshot.status)))
        return {};
    for (const auto& output : snapshot.outbox) {
        if (!valid_output(output)) return {};
    }
    std::unordered_set<uint64_t> pending_ids;
    pending_ids.reserve(snapshot.pending.size());
    for (const auto& pending : snapshot.pending) {
        if (pending.client_order_id == 0 || pending.quantity <= 0 ||
            !pending_ids.insert(pending.client_order_id).second)
            return {};
    }
    std::unordered_set<uint64_t> report_ids;
    report_ids.reserve(snapshot.processed_reports.size());
    for (const uint64_t report_seq : snapshot.processed_reports) {
        if (report_seq == 0 || !report_ids.insert(report_seq).second) return {};
    }
    Writer writer;
    writer.u32(kMagic);
    writer.u32(snapshot.version);
    encode_config(writer, snapshot.config);
    writer.u8(static_cast<uint8_t>(snapshot.status));
    encode_market(writer, snapshot.market);
    writer.u8(snapshot.has_market ? 1 : 0);
    writer.u8(snapshot.start_requested ? 1 : 0);
    writer.u8(snapshot.reservation_pending ? 1 : 0);
    writer.u8(snapshot.reservation_held ? 1 : 0);
    writer.u64(snapshot.reservation_request_id);
    writer.u64(snapshot.reserve_request_id);
    writer.u64(snapshot.release_request_id);
    writer.i64(snapshot.filled_qty);
    writer.i64(snapshot.avg_fill_price_e4);
    writer.i64(snapshot.next_slice_ns);
    writer.u64(snapshot.next_client_order_seq);
    writer.u64(snapshot.next_client_order_id);
    writer.i64(snapshot.pov_last_volume);
    writer.u8(snapshot.pov_has_volume ? 1 : 0);
    writer.u32(static_cast<uint32_t>(snapshot.pending.size()));
    for (const auto& pending : snapshot.pending) {
        writer.u64(pending.client_order_id);
        writer.i64(pending.quantity);
    }
    writer.u32(static_cast<uint32_t>(snapshot.processed_reports.size()));
    for (const uint64_t report_seq : snapshot.processed_reports) writer.u64(report_seq);
    // Keep the outbox at the end so snapshots written by version 1 (before
    // the outbox field existed) remain readable as an empty outbox.
    writer.u32(static_cast<uint32_t>(snapshot.outbox.size()));
    for (const auto& output : snapshot.outbox) {
        writer.u8(output.kind);
        writer.string(output.payload);
    }
    return std::move(writer).finish();
}

bool decode_strategy_snapshot(std::string_view encoded, StrategySnapshot& snapshot)
{
    Reader reader(encoded);
    StrategySnapshot decoded;
    uint32_t magic = 0;
    uint32_t version = 0;
    uint8_t status = 0;
    uint8_t flags[4]{};
    uint32_t count = 0;
    uint8_t pov_has_volume = 0;
    if (!reader.u32(magic) || magic != kMagic || !reader.u32(version) ||
        (version != StrategySnapshot::kLegacyVersion && version != StrategySnapshot::kVersion) ||
        !decode_config(reader, decoded.config) || !reader.u8(status) || !valid_status(status) ||
        !decode_market(reader, decoded.market) ||
        !reader.u8(flags[0]) || !reader.u8(flags[1]) || !reader.u8(flags[2]) || !reader.u8(flags[3]) ||
        !reader.u64(decoded.reservation_request_id) || !reader.u64(decoded.reserve_request_id) ||
        !reader.u64(decoded.release_request_id) || !reader.i64(decoded.filled_qty) ||
        !reader.i64(decoded.avg_fill_price_e4) || !reader.i64(decoded.next_slice_ns) ||
        !reader.u64(decoded.next_client_order_seq) || !reader.u64(decoded.next_client_order_id) ||
        !reader.i64(decoded.pov_last_volume) ||
        !reader.u8(pov_has_volume) || !reader.u32(count) || count > kMaxPending)
        return false;
    decoded.version = version;
    decoded.status = static_cast<ParentStatus>(status);
    decoded.has_market = flags[0] != 0;
    decoded.start_requested = flags[1] != 0;
    decoded.reservation_pending = flags[2] != 0;
    decoded.reservation_held = flags[3] != 0;
    decoded.pov_has_volume = pov_has_volume != 0;
    if (!valid_snapshot_header(decoded) || pov_has_volume > 1 || flags[0] > 1 || flags[1] > 1 || flags[2] > 1 ||
        flags[3] > 1)
        return false;
    decoded.pending.clear();
    decoded.pending.reserve(count);
    std::unordered_set<uint64_t> pending_ids;
    pending_ids.reserve(count);
    for (uint32_t i = 0; i != count; ++i) {
        StrategySnapshot::PendingChild pending{};
        if (!reader.u64(pending.client_order_id) || !reader.i64(pending.quantity) ||
            pending.client_order_id == 0 || pending.quantity <= 0 ||
            !pending_ids.insert(pending.client_order_id).second)
            return false;
        decoded.pending.push_back(pending);
    }
    if (!reader.u32(count) || count > kMaxEntries) return false;
    decoded.processed_reports.clear();
    decoded.processed_reports.reserve(count);
    std::unordered_set<uint64_t> report_ids;
    report_ids.reserve(count);
    for (uint32_t i = 0; i != count; ++i) {
        uint64_t report_seq = 0;
        if (!reader.u64(report_seq) || report_seq == 0 || !report_ids.insert(report_seq).second) return false;
        decoded.processed_reports.push_back(report_seq);
    }
    decoded.outbox.clear();
    if (!reader.done()) {
        if (!reader.u32(count) || count > kMaxOutbox) return false;
        decoded.outbox.reserve(count);
        for (uint32_t i = 0; i != count; ++i) {
            StrategySnapshot::PendingOutput output{};
            if (!reader.u8(output.kind) || !reader.string(output.payload) || !valid_output(output)) return false;
            decoded.outbox.push_back(std::move(output));
        }
    }
    if (!reader.done()) return false;
    snapshot = std::move(decoded);
    return true;
}

bool MemoryStrategyStateStore::load(uint64_t parent_id, StrategySnapshot& snapshot)
{
    for (const auto& item : snapshots_) {
        if (item.first == parent_id) {
            snapshot = item.second;
            return true;
        }
    }
    snapshot = StrategySnapshot{};
    return true;
}

bool MemoryStrategyStateStore::load_all(std::vector<StrategySnapshot>& snapshots)
{
    snapshots.clear();
    snapshots.reserve(snapshots_.size());
    for (const auto& item : snapshots_) snapshots.push_back(item.second);
    return true;
}

bool MemoryStrategyStateStore::commit(const StrategySnapshot& snapshot)
{
    const std::string encoded = encode_strategy_snapshot(snapshot);
    if (encoded.empty()) return false;
    for (auto& item : snapshots_) {
        if (item.first == snapshot.config.parent_id) {
            item.second = snapshot;
            return true;
        }
    }
    snapshots_.emplace_back(snapshot.config.parent_id, snapshot);
    return true;
}

std::string RedisStrategyStateStore::key(uint64_t parent_id) const
{
    return key_prefix_ + std::to_string(parent_id);
}

bool RedisStrategyStateStore::load(uint64_t parent_id, StrategySnapshot& snapshot)
{
    if (parent_id == 0) return false;
    std::string encoded;
    if (!cache_.get(key(parent_id), encoded)) {
        // RedisCache reports both a missing key and a failed GET as false.
        // A failed health probe must stop recovery instead of silently
        // starting an empty strategy set.
        if (!cache_.ping()) return false;
        snapshot = StrategySnapshot{};
        return true;
    }
    StrategySnapshot decoded;
    if (!decode_strategy_snapshot(encoded, decoded) || decoded.config.parent_id != parent_id) return false;
    snapshot = std::move(decoded);
    return true;
}

bool RedisStrategyStateStore::load_all(std::vector<StrategySnapshot>& snapshots)
{
    snapshots.clear();
    // RedisCache preloads the namespace during construction.  An empty local
    // snapshot is only authoritative when that scan completed successfully;
    // otherwise a transient SCAN outage could make the engine start with no
    // executors and silently abandon live parent orders.
    if (!cache_.durable_load_ok() || !cache_.ping()) return false;
    const std::string prefix = std::string(cache_.key_prefix()) + key_prefix_;
    for (const auto& entry : cache_.local_snapshot()) {
        if (entry.first.rfind(prefix, 0) != 0 || entry.first.size() == prefix.size()) continue;
        StrategySnapshot decoded;
        if (!decode_strategy_snapshot(entry.second, decoded)) return false;
        const std::string_view suffix(entry.first.data() + prefix.size(), entry.first.size() - prefix.size());
        if (suffix.empty() || decoded.config.parent_id == 0 ||
            suffix != std::to_string(decoded.config.parent_id))
            return false;
        snapshots.push_back(std::move(decoded));
    }
    return true;
}

bool RedisStrategyStateStore::commit(const StrategySnapshot& snapshot)
{
    if (snapshot.config.parent_id == 0) return false;
    const std::string encoded = encode_strategy_snapshot(snapshot);
    return !encoded.empty() && cache_.put_sync(key(snapshot.config.parent_id), encoded);
}

}  // namespace lumin::strategy
