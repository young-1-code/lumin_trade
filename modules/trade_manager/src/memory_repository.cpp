#include "lumin/trade_manager/repository.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

namespace lumin::trade_manager {
namespace {

OrderState order_state_from_report(const wire::ExecutionReport& report, int64_t order_qty)
{
    switch (static_cast<wire::RptType>(report.rpt_type)) {
        case wire::RptType::kAck:
            return OrderState::kAcked;
        case wire::RptType::kFill:
            return order_qty > 0 && report.filled_qty >= order_qty
                       ? OrderState::kFilled
                       : OrderState::kPartFilled;
        case wire::RptType::kCancelled:
        case wire::RptType::kCancelRejected:
            return OrderState::kCancelled;
        case wire::RptType::kRejected:
        case wire::RptType::kRiskRejected:
            return OrderState::kRejected;
        case wire::RptType::kExpired:
            return OrderState::kExpired;
    }
    return OrderState::kPending;
}

}  // namespace

struct MemoryTradeRepository::Impl {
    mutable std::mutex mutex;
    uint64_t next_outbox_id = 1;
    std::map<uint64_t, TradeCommand> commands;
    std::map<uint64_t, CommandAck> command_acks;
    std::map<uint64_t, uint64_t> idempotency_to_command;
    std::map<uint64_t, OutboxRecord> outbox;
    std::map<uint64_t, TradeOrder> orders;
    std::map<uint64_t, TradeFill> fill_rows;
    std::map<std::pair<std::string, uint32_t>, StreamCheckpoint> checkpoints;
    // The sequence is shared by ordinary and parent IDs, which occupy the
    // same wire layout.  Persisting the idempotency key makes allocation
    // stable across retries while the scope counter guarantees uniqueness.
    std::map<std::tuple<uint32_t, uint16_t, uint8_t, std::string>, uint32_t> scoped_sequences;
    std::map<std::tuple<uint32_t, uint16_t, uint8_t>, uint32_t> next_scoped_sequence;
    std::set<uint64_t> event_ids;
    std::set<uint64_t> fill_ids;
    std::set<uint64_t> ledger_event_ids;
    size_t order_events = 0;
    size_t ledger_entries = 0;
};

MemoryTradeRepository::MemoryTradeRepository() : impl_(std::make_unique<Impl>()) {}

MemoryTradeRepository::~MemoryTradeRepository() = default;

int MemoryTradeRepository::persist_command(const TradeCommand& command,
                                           const TradeOrder& order,
                                           const OutboxRecord& requested_outbox,
                                           CommandAck& ack,
                                           CommandAck* existing_ack)
{
    if (command.command_id == 0 || order.order_id == 0 || requested_outbox.payload_size == 0) {
        return kTmErrInvalidArgument;
    }
    if (requested_outbox.payload_size > kMaxOutboxPayload) return kTmErrInvalidArgument;

    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto duplicate = impl_->commands.find(command.command_id);
    if (duplicate == impl_->commands.end() && command.idempotency_hash != 0) {
        const auto id_it = impl_->idempotency_to_command.find(command.idempotency_hash);
        if (id_it != impl_->idempotency_to_command.end()) duplicate = impl_->commands.find(id_it->second);
    }
    if (duplicate != impl_->commands.end()) {
        const auto ack_it = impl_->command_acks.find(duplicate->first);
        if (ack_it == impl_->command_acks.end()) return kTmErrRepository;
        if (existing_ack != nullptr) *existing_ack = ack_it->second;
        ack = ack_it->second;
        ack.duplicate = 1;
        return kTmErrDuplicate;
    }

    if (impl_->commands.find(command.command_id) != impl_->commands.end()) return kTmErrConflict;
    const bool order_exists = impl_->orders.find(order.order_id) != impl_->orders.end();
    if (order_exists && command.kind == TradeCommandKind::kOrder) return kTmErrConflict;

    TradeCommand stored_command = command;
    stored_command.state = CommandState::kDispatchPending;
    OutboxRecord stored_outbox = requested_outbox;
    stored_outbox.outbox_id = impl_->next_outbox_id++;
    stored_outbox.command_id = command.command_id;
    stored_outbox.order_id = order.order_id;
    stored_outbox.request_id = command.request_id;
    stored_outbox.state = OutboxState::kPending;
    stored_outbox.attempts = 0;
    stored_outbox.last_error = 0;

    CommandAck stored_ack{};
    stored_ack.command_id = command.command_id;
    stored_ack.order_id = order.order_id;
    stored_ack.parent_id = command.parent_id;
    stored_ack.request_id = command.request_id;
    stored_ack.idempotency_hash = command.idempotency_hash;
    stored_ack.state = CommandState::kDispatchPending;
    stored_ack.accepted_ts_ns = command.created_ts_ns;

    impl_->commands.emplace(command.command_id, stored_command);
    if (!order_exists) impl_->orders.emplace(order.order_id, order);
    impl_->outbox.emplace(stored_outbox.outbox_id, stored_outbox);
    impl_->command_acks.emplace(command.command_id, stored_ack);
    if (command.idempotency_hash != 0) {
        impl_->idempotency_to_command.emplace(command.idempotency_hash, command.command_id);
    }
    ack = stored_ack;
    if (existing_ack != nullptr) *existing_ack = {};
    return 0;
}

int MemoryTradeRepository::claim_outbox(int64_t now_ns, OutboxRecord& outbox)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    for (auto& item : impl_->outbox) {
        OutboxRecord& candidate = item.second;
        const bool ready = (candidate.state == OutboxState::kPending || candidate.state == OutboxState::kRetry ||
                            candidate.state == OutboxState::kDispatching) &&
                           candidate.next_attempt_ts_ns <= now_ns;
        if (!ready)
            continue;
        candidate.state = OutboxState::kDispatching;
        ++candidate.attempts;
        candidate.next_attempt_ts_ns = dispatch_lease_deadline(now_ns);
        outbox = candidate;
        return 0;
    }
    return kTmErrNoData;
}

int MemoryTradeRepository::mark_outbox_dispatched(uint64_t outbox_id, int64_t now_ns)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->outbox.find(outbox_id);
    if (it == impl_->outbox.end()) return kTmErrNotFound;
    if (it->second.state != OutboxState::kDispatching) return kTmErrConflict;
    it->second.state = OutboxState::kDispatched;
    it->second.next_attempt_ts_ns = now_ns;
    const auto command_it = impl_->command_acks.find(it->second.command_id);
    if (command_it != impl_->command_acks.end()) command_it->second.state = CommandState::kDispatched;
    const auto stored_command = impl_->commands.find(it->second.command_id);
    if (stored_command != impl_->commands.end()) stored_command->second.state = CommandState::kDispatched;
    return 0;
}

int MemoryTradeRepository::mark_outbox_retry(uint64_t outbox_id, int error_code, int64_t next_attempt_ns)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->outbox.find(outbox_id);
    if (it == impl_->outbox.end()) return kTmErrNotFound;
    if (it->second.state != OutboxState::kDispatching) return kTmErrConflict;
    it->second.state = OutboxState::kRetry;
    it->second.last_error = error_code;
    it->second.next_attempt_ts_ns = next_attempt_ns;
    const auto command_it = impl_->command_acks.find(it->second.command_id);
    if (command_it != impl_->command_acks.end()) command_it->second.state = CommandState::kDispatchPending;
    const auto stored_command = impl_->commands.find(it->second.command_id);
    if (stored_command != impl_->commands.end()) stored_command->second.state = CommandState::kDispatchPending;
    return 0;
}

int MemoryTradeRepository::append_order_event(const TradeOrderEvent& event, bool& applied_to_current)
{
    if (event.event_id == 0 || event.order_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->event_ids.insert(event.event_id).second) {
        applied_to_current = false;
        return kTmErrDuplicate;
    }
    ++impl_->order_events;
    auto order_it = impl_->orders.find(event.order_id);
    if (order_it == impl_->orders.end()) {
        TradeOrder order{};
        order.order_id = event.order_id;
        order.parent_id = event.parent_id;
        order.client_order_id = event.client_order_id;
        order.version = 0;
        order_it = impl_->orders.emplace(order.order_id, order).first;
    }
    TradeOrder& order = order_it->second;
    applied_to_current = event.version > order.version;
    if (!applied_to_current) return 0;
    order.parent_id = event.parent_id != 0 ? event.parent_id : order.parent_id;
    order.client_order_id = event.client_order_id != 0 ? event.client_order_id : order.client_order_id;
    order.state = event.state;
    order.price = event.price != 0 ? event.price : order.price;
    order.qty = event.qty != 0 ? event.qty : order.qty;
    order.filled_qty = event.filled_qty;
    order.avg_fill_price = event.avg_fill_price;
    order.version = event.version;
    order.updated_ts_ns = event.ts_ns;
    return 0;
}

int MemoryTradeRepository::record_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied)
{
    if (event_id == 0 || child.client_order_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->event_ids.insert(event_id).second) {
        applied = false;
        return kTmErrDuplicate;
    }
    const uint64_t order_id = child.client_order_id;
    auto order_it = impl_->orders.find(order_id);
    if (order_it == impl_->orders.end()) {
        TradeOrder order{};
        order.order_id = order_id;
        order.parent_id = child.parent_id;
        order.client_order_id = child.client_order_id;
        order.acct_id = child.acct_id;
        order.prod_id = child.prod_id;
        order.symbol = read_symbol(child.symbol, sizeof(child.symbol));
        order.kind = child.parent_id == 0 ? OrderKind::kOrdinary : OrderKind::kChild;
        order.biz = child.biz;
        order.side = child.side;
        order.type = child.type;
        order.price = child.price;
        order.qty = child.qty;
        // ChildOrderMsg 没有独立的业务版本；event_id 只做事实幂等键，不能拿
        // 与网关 report_seq 比较，否则帧时间哈希可能大于后续回报序号。
        order.version = 0;
        order.updated_ts_ns = child.signal_ts_ns;
        impl_->orders.emplace(order_id, order);
        applied = true;
        return 0;
    }
    applied = false;
    return 0;
}

int MemoryTradeRepository::record_execution_report(const wire::ExecutionReport& report,
                                                   uint64_t event_id,
                                                   bool& applied)
{
    if (event_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->event_ids.insert(event_id).second) {
        applied = false;
        return kTmErrDuplicate;
    }
    // The manager's order_id is the durable business key, while cl_ord_id is
    // allocated by trade_gateway.  A report therefore must resolve through
    // client_order_id first; using cl_ord_id as the primary key creates a
    // second phantom order and leaves the submitted order pending.
    uint64_t order_id = report.client_order_id != 0 ? report.client_order_id
                                             : (report.cl_ord_id != 0 ? report.cl_ord_id : event_id);
    auto order_it = impl_->orders.end();
    if (report.client_order_id != 0) {
        for (auto it = impl_->orders.begin(); it != impl_->orders.end(); ++it) {
            if (it->second.client_order_id == report.client_order_id) {
                order_it = it;
                order_id = it->first;
                break;
            }
        }
    }
    if (order_it == impl_->orders.end()) order_it = impl_->orders.find(order_id);
    if (order_it == impl_->orders.end()) {
        TradeOrder order{};
        order.order_id = order_id;
        order.parent_id = report.parent_id;
        order.client_order_id = report.client_order_id;
        order.cl_ord_id = report.cl_ord_id;
        order.acct_id = report.acct_id;
        order.prod_id = report.prod_id;
        order.symbol = read_symbol(report.symbol, sizeof(report.symbol));
        order.kind = report.parent_id == 0 ? OrderKind::kOrdinary : OrderKind::kChild;
        order.biz = report.biz;
        order.side = report.side;
        order.version = 0;
        order_it = impl_->orders.emplace(order_id, order).first;
    }
    TradeOrder& order = order_it->second;
    const uint64_t version = report.report_seq != 0 ? report.report_seq : event_id;
    applied = version > order.version;
    if (applied) {
        order.parent_id = report.parent_id != 0 ? report.parent_id : order.parent_id;
        order.client_order_id = report.client_order_id != 0 ? report.client_order_id : order.client_order_id;
        order.cl_ord_id = report.cl_ord_id != 0 ? report.cl_ord_id : order.cl_ord_id;
        // A fill's qty is the increment for this execution report, while the
        // current order quantity is the original requested quantity. Preserve
        // the latter so a partial fill cannot be mistaken for a full fill.
        const int64_t original_qty = order.qty != 0 ? order.qty : report.qty;
        if (report.rpt_type == static_cast<uint8_t>(wire::RptType::kCancelRejected)) {
            // A rejected cancel leaves the live order in its previous state.
            // There is no separate cancel-rejected value in the projection
            // enum, so keep the last authoritative state.
        } else {
            order.state = order_state_from_report(report, original_qty);
        }
        order.price = report.price;
        if (order.qty == 0 || report.rpt_type == static_cast<uint8_t>(wire::RptType::kAck)) {
            order.qty = report.qty;
        }
        order.filled_qty = report.filled_qty;
        order.avg_fill_price = report.avg_fill_price;
        order.version = version;
        order.updated_ts_ns = report.ts_ns;
    }
    if (report.rpt_type == static_cast<uint8_t>(wire::RptType::kFill)) {
        const uint64_t fill_id = report.fill_no != 0 ? report.fill_no : event_id;
        if (impl_->fill_ids.insert(fill_id).second) {
            TradeFill fill{};
            fill.fill_id = fill_id;
            fill.event_id = event_id;
            fill.order_id = order_id;
            fill.cl_ord_id = report.cl_ord_id;
            fill.fill_no = report.fill_no;
            fill.acct_id = report.acct_id;
            fill.prod_id = report.prod_id;
            fill.symbol = read_symbol(report.symbol, sizeof(report.symbol));
            fill.side = report.side;
            fill.price = report.price;
            fill.qty = report.qty;
            fill.ts_ns = report.ts_ns;
            impl_->fill_rows.emplace(fill_id, std::move(fill));
        }
    }
    return 0;
}

int MemoryTradeRepository::record_reservation_event(const wire::ResvEvent& event,
                                                    uint64_t event_id,
                                                    bool& applied)
{
    if (event_id == 0 || event.parent_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->ledger_event_ids.insert(event_id).second) {
        applied = false;
        return kTmErrDuplicate;
    }
    ++impl_->ledger_entries;
    applied = true;
    return 0;
}

size_t MemoryTradeRepository::command_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->commands.size();
}

size_t MemoryTradeRepository::outbox_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->outbox.size();
}

size_t MemoryTradeRepository::pending_outbox_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    size_t count = 0;
    for (const auto& item : impl_->outbox) {
        if (item.second.state == OutboxState::kPending || item.second.state == OutboxState::kRetry) ++count;
    }
    return count;
}

size_t MemoryTradeRepository::order_event_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->order_events;
}

size_t MemoryTradeRepository::fill_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->fill_rows.size();
}

size_t MemoryTradeRepository::ledger_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->ledger_entries;
}

bool MemoryTradeRepository::get_order(uint64_t order_id, TradeOrder& order) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->orders.find(order_id);
    if (it == impl_->orders.end()) return false;
    order = it->second;
    return true;
}

bool MemoryTradeRepository::get_command_ack(uint64_t command_id, CommandAck& ack) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->command_acks.find(command_id);
    if (it == impl_->command_acks.end()) return false;
    ack = it->second;
    return true;
}

int MemoryTradeRepository::list_orders(uint64_t account_id,
                                        uint64_t parent_id,
                                        uint32_t limit,
                                        std::vector<TradeOrder>& orders) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    orders.clear();
    const size_t max_rows = limit == 0 ? 100 : std::min<size_t>(limit, 1000);
    for (const auto& item : impl_->orders) {
        const TradeOrder& order = item.second;
        if (account_id != 0 && order.acct_id != account_id) continue;
        if (parent_id != 0 && order.parent_id != parent_id && order.order_id != parent_id) continue;
        orders.push_back(order);
        if (orders.size() >= max_rows) break;
    }
    return 0;
}

int MemoryTradeRepository::list_fills(uint64_t account_id,
                                       uint64_t order_id,
                                       uint32_t limit,
                                       std::vector<TradeFill>& fills) const
{
    return list_fills_range(account_id, order_id, 0, 0, limit, fills);
}

int MemoryTradeRepository::list_fills_range(uint64_t account_id,
                                            uint64_t order_id,
                                            int64_t from_ts_ns,
                                            int64_t to_ts_ns,
                                            uint32_t limit,
                                            std::vector<TradeFill>& fills) const
{
    if ((from_ts_ns != 0 && to_ts_ns != 0 && from_ts_ns >= to_ts_ns) || from_ts_ns < 0 || to_ts_ns < 0) {
        return kTmErrInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    fills.clear();
    const size_t max_rows = limit == 0 ? 100 : std::min<size_t>(limit, 1000);
    for (const auto& item : impl_->fill_rows) {
        const TradeFill& fill = item.second;
        if (account_id != 0 && fill.acct_id != account_id) continue;
        if (order_id != 0 && fill.order_id != order_id) continue;
        if (from_ts_ns != 0 && fill.ts_ns < from_ts_ns) continue;
        if (to_ts_ns != 0 && fill.ts_ns >= to_ts_ns) continue;
        fills.push_back(fill);
        if (fills.size() >= max_rows) break;
    }
    return 0;
}

int MemoryTradeRepository::list_positions(uint32_t, uint32_t, std::vector<TradePositionSnapshot>& positions) const
{
    positions.clear();
    return kTmErrUnsupported;
}

int MemoryTradeRepository::get_funds(uint32_t, TradeFundsSnapshot&) const
{
    return kTmErrUnsupported;
}

int MemoryTradeRepository::get_margin_debt(uint32_t, TradeMarginDebtSnapshot&) const
{
    return kTmErrUnsupported;
}

int MemoryTradeRepository::load_checkpoint(const std::string& stream_name,
                                           uint32_t source_id,
                                           StreamCheckpoint& checkpoint) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->checkpoints.find({stream_name, source_id});
    if (it == impl_->checkpoints.end()) return kTmErrNotFound;
    checkpoint = it->second;
    return 0;
}

int MemoryTradeRepository::save_checkpoint(const StreamCheckpoint& checkpoint)
{
    if (checkpoint.stream_name.empty()) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->checkpoints[{checkpoint.stream_name, checkpoint.source_id}] = checkpoint;
    return 0;
}

int MemoryTradeRepository::allocate_scoped_sequence(uint32_t account_id,
                                                     uint16_t date_days,
                                                     uint8_t id_namespace,
                                                     const std::string& idempotency_key,
                                                     uint32_t& sequence)
{
    if (account_id == 0 || id_namespace == 0 || idempotency_key.empty()) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto key = std::make_tuple(account_id, date_days, id_namespace, idempotency_key);
    const auto existing = impl_->scoped_sequences.find(key);
    if (existing != impl_->scoped_sequences.end()) {
        sequence = existing->second;
        return 0;
    }
    const auto scope = std::make_tuple(account_id, date_days, id_namespace);
    uint32_t& next = impl_->next_scoped_sequence[scope];
    if (next == 0) next = 1;
    sequence = next++;
    if (sequence == 0) return kTmErrConflict;
    impl_->scoped_sequences.emplace(key, sequence);
    return 0;
}

}  // namespace lumin::trade_manager
