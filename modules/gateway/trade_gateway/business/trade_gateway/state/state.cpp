#include "trade_gateway/state/state.hpp"

#include <cstring>
#include <string_view>
#include <utility>

namespace lumin::trade_gateway {
namespace {

constexpr uint32_t kMagic = 0x4c525331;  // LRS1
constexpr uint32_t kMaxEntries = 1'000'000;
constexpr uint32_t kMaxString = 4 * 1024 * 1024;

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
        static_assert(sizeof(encoded) == sizeof(value));
        std::memcpy(&encoded, &value, sizeof(encoded));
        u64(encoded);
    }

    void string(std::string_view value)
    {
        u32(static_cast<uint32_t>(value.size()));
        if (!value.empty()) data_.append(value.data(), value.size());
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
        for (unsigned i = 0; i != 4; ++i) value |= static_cast<uint32_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8);
        return true;
    }

    bool u64(uint64_t& value)
    {
        if (remaining() < 8) return false;
        value = 0;
        for (unsigned i = 0; i != 8; ++i) value |= static_cast<uint64_t>(static_cast<uint8_t>(data_[offset_++])) << (i * 8);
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

void encode_request(Writer& writer, const OrderRequest& request)
{
    writer.u64(request.request_id);
    writer.string(request.idempotency_key);
    writer.u64(request.account_id);
    writer.string(request.symbol);
    writer.u8(static_cast<uint8_t>(request.side));
    writer.i64(request.price_e4);
    writer.i64(request.quantity);
    writer.u8(static_cast<uint8_t>(request.asset_class));
    writer.u32(static_cast<uint32_t>(request.vendor));
    writer.u8(request.position_flag);
}

bool decode_request(Reader& reader, OrderRequest& request)
{
    uint8_t side = 0;
    uint8_t asset_class = 0;
    uint8_t position_flag = 0;
    uint32_t vendor = 0;
    if (!reader.u64(request.request_id) || !reader.string(request.idempotency_key) || !reader.u64(request.account_id) ||
        !reader.string(request.symbol) || !reader.u8(side) || side > static_cast<uint8_t>(Side::kSell) ||
        !reader.i64(request.price_e4) || !reader.i64(request.quantity) || !reader.u8(asset_class) ||
        !reader.u32(vendor) || !reader.u8(position_flag) || asset_class < static_cast<uint8_t>(AssetClass::kStock) ||
        asset_class > static_cast<uint8_t>(AssetClass::kFutures) || vendor > 0xffffU)
        return false;
    request.side = static_cast<Side>(side);
    request.asset_class = static_cast<AssetClass>(asset_class);
    request.vendor = static_cast<Vendor>(vendor);
    request.position_flag = position_flag;
    return true;
}

void encode_order(Writer& writer, const Order& order)
{
    writer.u64(order.cl_ord_id);
    encode_request(writer, order.request);
    writer.u8(static_cast<uint8_t>(order.status));
    writer.i64(order.leaves_qty);
    writer.i64(order.cum_qty);
    writer.i64(order.avg_price_e4);
    writer.u64(order.last_report_seq);
}

bool decode_order(Reader& reader, Order& order)
{
    uint8_t status = 0;
    if (!reader.u64(order.cl_ord_id) || !decode_request(reader, order.request) || !reader.u8(status) ||
        status > static_cast<uint8_t>(OrderStatus::kCancelRejected) || !reader.i64(order.leaves_qty) ||
        !reader.i64(order.cum_qty) || !reader.i64(order.avg_price_e4) || !reader.u64(order.last_report_seq))
        return false;
    order.status = static_cast<OrderStatus>(status);
    return true;
}

std::string encode_snapshot(const StateSnapshot& snapshot)
{
    Writer writer;
    writer.u32(kMagic);
    writer.u32(snapshot.version);
    writer.u64(snapshot.revision);
    writer.u64(snapshot.next_cl_ord_id);
    writer.u64(snapshot.gateway_seq);
    writer.u8(static_cast<uint8_t>(snapshot.last_event));

    writer.u32(static_cast<uint32_t>(snapshot.orders.size()));
    for (const auto& entry : snapshot.orders) encode_order(writer, entry.second);

    writer.u32(static_cast<uint32_t>(snapshot.idempotency.size()));
    for (const auto& entry : snapshot.idempotency) {
        writer.string(entry.first);
        writer.u64(entry.second);
    }

    writer.u32(static_cast<uint32_t>(snapshot.processed_reports.size()));
    for (const uint64_t report_seq : snapshot.processed_reports) writer.u64(report_seq);
    return std::move(writer).finish();
}

bool decode_snapshot(std::string_view encoded, StateSnapshot& snapshot)
{
    Reader reader(encoded);
    uint32_t magic = 0;
    uint32_t version = 0;
    uint8_t event = 0;
    uint32_t count = 0;
    if (!reader.u32(magic) || magic != kMagic || !reader.u32(version) || version != StateSnapshot::kVersion ||
        !reader.u64(snapshot.revision) || !reader.u64(snapshot.next_cl_ord_id) || !reader.u64(snapshot.gateway_seq) ||
        !reader.u8(event) || event > static_cast<uint8_t>(StateEvent::kCancelRejected) || !reader.u32(count) ||
        count > kMaxEntries)
        return false;

    StateSnapshot decoded;
    decoded.version = version;
    decoded.last_event = static_cast<StateEvent>(event);
    decoded.revision = snapshot.revision;
    decoded.next_cl_ord_id = snapshot.next_cl_ord_id;
    decoded.gateway_seq = snapshot.gateway_seq;
    decoded.orders.reserve(count);
    for (uint32_t i = 0; i != count; ++i) {
        Order order;
        if (!decode_order(reader, order)) return false;
        const uint64_t order_id = order.cl_ord_id;
        if (order_id == 0 || order_id >= decoded.next_cl_ord_id ||
            !decoded.orders.emplace(order_id, std::move(order)).second)
            return false;
    }

    if (!reader.u32(count) || count > kMaxEntries) return false;
    decoded.idempotency.reserve(count);
    for (uint32_t i = 0; i != count; ++i) {
        std::string key;
        uint64_t id = 0;
        if (!reader.string(key) || !reader.u64(id) || key.empty() || id == 0 || id >= decoded.next_cl_ord_id ||
            decoded.orders.find(id) == decoded.orders.end() || !decoded.idempotency.emplace(std::move(key), id).second)
            return false;
    }

    if (!reader.u32(count) || count > kMaxEntries) return false;
    decoded.processed_reports.reserve(count);
    for (uint32_t i = 0; i != count; ++i) {
        uint64_t report_seq = 0;
        if (!reader.u64(report_seq) || report_seq == 0 || !decoded.processed_reports.insert(report_seq).second) return false;
    }
    if (!reader.done() || decoded.next_cl_ord_id == 0) return false;
    snapshot = std::move(decoded);
    return true;
}

}  // namespace

bool RedisStateStore::load(StateSnapshot& snapshot)
{
    if (!cache_.durable_load_ok()) return false;
    std::string encoded;
    if (!cache_.get(key_, encoded)) {
        // RedisCache cannot encode a missing key separately from a failed
        // GET.  A ping after the miss keeps a transient Redis outage from
        // being mistaken for a first start and accidentally enabling an empty
        // gateway state.
        if (!cache_.ping()) return false;
        // 首次启动时没有快照是合法的空状态；之后的 SET 失败由 commit 返回 false。
        snapshot = StateSnapshot{};
        return true;
    }
    return decode_snapshot(encoded, snapshot);
}

bool RedisStateStore::commit(const StateSnapshot& snapshot)
{
    if (!cache_.durable_load_ok() || snapshot.version != StateSnapshot::kVersion || snapshot.next_cl_ord_id == 0 ||
        snapshot.orders.size() > kMaxEntries || snapshot.idempotency.size() > kMaxEntries ||
        snapshot.processed_reports.size() > kMaxEntries)
        return false;
    // 事件记录是慢路径审计投影，恢复只依赖下面的当前快照。先写事件再写
    // 快照时，即使快照提交失败，也不会让一个未提交状态出现在恢复结果中。
    const std::string event_key = key_ + ":events:" + std::to_string(snapshot.revision);
    const std::string event_value = std::to_string(snapshot.revision) + ":" +
                                    std::to_string(static_cast<unsigned>(snapshot.last_event));
    if (!cache_.put_sync(event_key, event_value)) return false;
    return cache_.put_sync(key_, encode_snapshot(snapshot));
}

}  // namespace lumin::trade_gateway
