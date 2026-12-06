#include "lumin/trade_manager/mysql_repository.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string_view>
#include <utility>

#ifdef LUMIN_TRADE_MANAGER_HAS_MYSQL
#if __has_include(<mysql/mysql.h>)
#include <mysql/mysql.h>
#elif __has_include(<mariadb/mysql.h>)
#include <mariadb/mysql.h>
#else
#include <mysql.h>
#endif
#endif

namespace lumin::trade_manager {

#ifndef LUMIN_TRADE_MANAGER_HAS_MYSQL

struct MysqlTradeRepository::Impl {};

std::shared_ptr<MysqlTradeRepository> MysqlTradeRepository::open(const Config&, std::string& error)
{
    error = "trade-manager was built without mysqlclient; install MySQL/MariaDB client development files";
    return {};
}

MysqlTradeRepository::MysqlTradeRepository(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
MysqlTradeRepository::~MysqlTradeRepository() = default;

#define LUMIN_TM_MYSQL_UNAVAILABLE(name, signature) \
    int MysqlTradeRepository::name signature { return kTmErrUnsupported; }
LUMIN_TM_MYSQL_UNAVAILABLE(persist_command, (const TradeCommand&, const TradeOrder&, const OutboxRecord&, CommandAck&, CommandAck*))
LUMIN_TM_MYSQL_UNAVAILABLE(claim_outbox, (int64_t, OutboxRecord&))
LUMIN_TM_MYSQL_UNAVAILABLE(mark_outbox_dispatched, (uint64_t, int64_t))
LUMIN_TM_MYSQL_UNAVAILABLE(mark_outbox_retry, (uint64_t, int, int64_t))
LUMIN_TM_MYSQL_UNAVAILABLE(append_order_event, (const TradeOrderEvent&, bool&))
LUMIN_TM_MYSQL_UNAVAILABLE(record_child_order, (const wire::ChildOrderMsg&, uint64_t, bool&))
LUMIN_TM_MYSQL_UNAVAILABLE(record_execution_report, (const wire::ExecutionReport&, uint64_t, bool&))
LUMIN_TM_MYSQL_UNAVAILABLE(record_reservation_event, (const wire::ResvEvent&, uint64_t, bool&))
LUMIN_TM_MYSQL_UNAVAILABLE(allocate_scoped_sequence, (uint32_t, uint16_t, uint8_t, const std::string&, uint32_t&))
#undef LUMIN_TM_MYSQL_UNAVAILABLE

size_t MysqlTradeRepository::command_count() const { return 0; }
size_t MysqlTradeRepository::outbox_count() const { return 0; }
size_t MysqlTradeRepository::pending_outbox_count() const { return 0; }
size_t MysqlTradeRepository::order_event_count() const { return 0; }
size_t MysqlTradeRepository::fill_count() const { return 0; }
size_t MysqlTradeRepository::ledger_count() const { return 0; }
bool MysqlTradeRepository::get_order(uint64_t, TradeOrder&) const { return false; }
bool MysqlTradeRepository::get_command_ack(uint64_t, CommandAck&) const { return false; }
int MysqlTradeRepository::list_orders(uint64_t, uint64_t, uint32_t, std::vector<TradeOrder>&) const
{
    return kTmErrUnsupported;
}
int MysqlTradeRepository::list_fills(uint64_t, uint64_t, uint32_t, std::vector<TradeFill>&) const
{
    return kTmErrUnsupported;
}
int MysqlTradeRepository::list_positions(uint32_t, uint32_t, std::vector<TradePositionSnapshot>&) const
{
    return kTmErrUnsupported;
}
int MysqlTradeRepository::get_funds(uint32_t, TradeFundsSnapshot&) const { return kTmErrUnsupported; }
int MysqlTradeRepository::get_margin_debt(uint32_t, TradeMarginDebtSnapshot&) const { return kTmErrUnsupported; }
int MysqlTradeRepository::list_fills_range(uint64_t,
                                           uint64_t,
                                           int64_t,
                                           int64_t,
                                           uint32_t,
                                           std::vector<TradeFill>&) const
{
    return kTmErrUnsupported;
}
int MysqlTradeRepository::load_checkpoint(const std::string&, uint32_t, StreamCheckpoint&) const
{
    return kTmErrUnsupported;
}
int MysqlTradeRepository::save_checkpoint(const StreamCheckpoint&)
{
    return kTmErrUnsupported;
}

#else

namespace {

uint64_t parse_u64(const char* value)
{
    if (value == nullptr) return 0;
    return std::strtoull(value, nullptr, 10);
}

int64_t parse_i64(const char* value)
{
    if (value == nullptr) return 0;
    return std::strtoll(value, nullptr, 10);
}

int32_t parse_i32(const char* value)
{
    return static_cast<int32_t>(parse_i64(value));
}

uint32_t parse_u32(const char* value)
{
    return static_cast<uint32_t>(parse_u64(value));
}

std::string sql_quote(MYSQL* db, std::string_view value)
{
    std::string result;
    result.resize(value.size() * 2 + 1);
    const unsigned long length = mysql_real_escape_string(db,
                                                          result.data(),
                                                          value.data(),
                                                          static_cast<unsigned long>(value.size()));
    result.resize(length);
    return "'" + result + "'";
}

std::string sql_u64(uint64_t value) { return std::to_string(value); }
std::string sql_i64(int64_t value) { return std::to_string(value); }

std::string sql_nullable_u64(uint64_t value)
{
    return value == 0 ? "NULL" : std::to_string(value);
}

std::string sql_hex(const uint8_t* data, size_t size)
{
    static constexpr char digits[] = "0123456789abcdef";
    std::string result = "X'";
    result.reserve(size * 2 + 3);
    for (size_t i = 0; i < size; ++i) {
        result.push_back(digits[data[i] >> 4]);
        result.push_back(digits[data[i] & 0x0f]);
    }
    result.push_back('\'');
    return result;
}

std::string mysql_error_text(MYSQL* db)
{
    return db == nullptr ? "mysql connection is null" : mysql_error(db);
}

bool exec_sql(MYSQL* db, const std::string& sql)
{
    if (db == nullptr || mysql_query(db, sql.c_str()) != 0) return false;
    // mysql_query() leaves a result set pending for SELECT statements.  The
    // repository mostly issues writes through this helper, but startup also
    // uses it for a zero-row schema probe.  Always consume and release a
    // result set so the next command is not rejected as "commands out of
    // sync" by libmysqlclient.
    if (mysql_field_count(db) != 0) {
        MYSQL_RES* result = mysql_store_result(db);
        if (result == nullptr) return false;
        mysql_free_result(result);
    }
    return true;
}

uint32_t bounded_limit(uint32_t limit) { return limit == 0 ? 100 : std::min<uint32_t>(limit, 1000); }

OrderState order_state_from_report(uint8_t report_type, int64_t order_qty, int64_t filled_qty)
{
    switch (static_cast<wire::RptType>(report_type)) {
        case wire::RptType::kAck: return OrderState::kAcked;
        case wire::RptType::kFill:
            // A fill report carries the incremental quantity.  The existing
            // row's qty is the only reliable total; the UPSERT below upgrades
            // to Filled when cumulative filled_qty reaches that total.
            (void)order_qty;
            (void)filled_qty;
            return OrderState::kPartFilled;
        case wire::RptType::kCancelled:
        case wire::RptType::kCancelRejected: return OrderState::kCancelled;
        case wire::RptType::kRejected:
        case wire::RptType::kRiskRejected: return OrderState::kRejected;
        case wire::RptType::kExpired: return OrderState::kExpired;
    }
    return OrderState::kPending;
}

bool parse_mysql_url(const std::string& url,
                    std::string& host,
                    uint16_t& port,
                    std::string& user,
                    std::string& password,
                    std::string& database)
{
    constexpr std::string_view scheme = "mysql://";
    if (url.substr(0, scheme.size()) != scheme) return false;
    std::string_view value(url);
    value.remove_prefix(scheme.size());
    const auto slash = value.find('/');
    std::string_view authority = value.substr(0, slash);
    if (authority.empty()) return false;
    const auto at = authority.rfind('@');
    bool parsed_legacy = false;
    std::string_view host_port = authority;
    if (at != std::string_view::npos) {
        const auto credentials = authority.substr(0, at);
        host_port = authority.substr(at + 1);
        const auto colon = credentials.find(':');
        user = std::string(credentials.substr(0, colon));
        password = colon == std::string_view::npos ? "" : std::string(credentials.substr(colon + 1));
        // config/env.toml historically used mysql://user@password:host:port/db,
        // while newer deployments use the standard user:password@host:port
        // spelling. Recognize the legacy form without weakening validation.
        if (colon == std::string_view::npos) {
            const auto legacy_password_end = host_port.find(':');
            const auto legacy_host_end = legacy_password_end == std::string_view::npos
                                             ? std::string_view::npos
                                             : host_port.find(':', legacy_password_end + 1);
            if (legacy_host_end != std::string_view::npos) {
                password = std::string(host_port.substr(0, legacy_password_end));
                host = std::string(host_port.substr(legacy_password_end + 1,
                                                     legacy_host_end - legacy_password_end - 1));
                const std::string port_text(host_port.substr(legacy_host_end + 1));
                const auto parsed = std::strtoul(port_text.c_str(), nullptr, 10);
                if (parsed == 0 || parsed > 65535) return false;
                port = static_cast<uint16_t>(parsed);
                parsed_legacy = true;
            }
        }
    }
    if (!parsed_legacy) {
        if (host_port.empty()) return false;
        const auto colon = host_port.rfind(':');
        if (colon == std::string_view::npos) host = std::string(host_port);
        else {
            host = std::string(host_port.substr(0, colon));
            const std::string port_text(host_port.substr(colon + 1));
            const auto parsed = std::strtoul(port_text.c_str(), nullptr, 10);
            if (parsed == 0 || parsed > 65535) return false;
            port = static_cast<uint16_t>(parsed);
        }
    }
    if (slash != std::string_view::npos) {
        std::string_view db = value.substr(slash + 1);
        const auto query = db.find_first_of("?#");
        if (query != std::string_view::npos) db = db.substr(0, query);
        database = std::string(db);
    }
    return !host.empty() && !database.empty() && !user.empty();
}

}  // namespace

struct MysqlTradeRepository::Impl {
    mutable std::mutex mutex;
    MYSQL* db = nullptr;
};

std::shared_ptr<MysqlTradeRepository> MysqlTradeRepository::open(const Config& input, std::string& error)
{
    Config config = input;
    if (!config.url.empty() && !parse_mysql_url(config.url, config.host, config.port, config.user,
                                                 config.password, config.database)) {
        error = "invalid MySQL URL; expected mysql://user:password@host:3306/database";
        return {};
    }
    if (config.host.empty() || config.user.empty() || config.database.empty()) {
        error = "MySQL host, user and database are required";
        return {};
    }
    auto impl = std::make_unique<Impl>();
    impl->db = mysql_init(nullptr);
    if (impl->db == nullptr) {
        error = "mysql_init failed";
        return {};
    }
    unsigned int timeout = config.connect_timeout_seconds;
    mysql_options(impl->db, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
    if (mysql_real_connect(impl->db,
                           config.host.c_str(),
                           config.user.c_str(),
                           config.password.c_str(),
                           config.database.c_str(),
                           config.port,
                           nullptr,
                           CLIENT_MULTI_STATEMENTS) == nullptr) {
        error = "MySQL connection failed: " + mysql_error_text(impl->db);
        mysql_close(impl->db);
        impl->db = nullptr;
        return {};
    }
    if (!exec_sql(impl->db, "SET time_zone = '+00:00'")) {
        error = "MySQL session initialization failed: " + mysql_error_text(impl->db);
        mysql_close(impl->db);
        impl->db = nullptr;
        return {};
    }
    // Fail with an actionable message when the deployment connected to the
    // server but never applied the trade-manager schema.  The repository does
    // not run DDL implicitly because production migration ownership and
    // privileges are separate from the order service.
    if (!exec_sql(impl->db, "SELECT 1 FROM trade_command LIMIT 0")) {
        error = "trade-manager schema is unavailable; apply modules/trade_manager/migrations/001_trade_manager.sql: " +
                mysql_error_text(impl->db);
        mysql_close(impl->db);
        impl->db = nullptr;
        return {};
    }
    if (!exec_sql(impl->db, "SELECT 1 FROM trade_id_allocator_scope LIMIT 0") ||
        !exec_sql(impl->db, "SELECT 1 FROM trade_id_allocator_key LIMIT 0")) {
        error = "trade-manager ID allocator schema is unavailable; apply modules/trade_manager/migrations/001_trade_manager.sql: " +
                mysql_error_text(impl->db);
        mysql_close(impl->db);
        impl->db = nullptr;
        return {};
    }
    return std::shared_ptr<MysqlTradeRepository>(new MysqlTradeRepository(std::move(impl)));
}

MysqlTradeRepository::MysqlTradeRepository(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

MysqlTradeRepository::~MysqlTradeRepository()
{
    if (impl_ != nullptr && impl_->db != nullptr) mysql_close(impl_->db);
}

int MysqlTradeRepository::persist_command(const TradeCommand& command,
                                           const TradeOrder& order,
                                           const OutboxRecord& outbox,
                                           CommandAck& ack,
                                           CommandAck* existing_ack)
{
    if (command.command_id == 0 || order.order_id == 0 || outbox.payload_size == 0 ||
        outbox.payload_size > kMaxOutboxPayload)
        return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    const auto load_ack = [&](uint64_t command_id, CommandAck& target) {
        const std::string sql = "SELECT command_id,order_id,parent_id,request_id,idempotency_hash,state,created_ts_ns FROM trade_command WHERE command_id=" +
                                sql_u64(command_id);
        if (mysql_query(db, sql.c_str()) != 0) return false;
        MYSQL_RES* result = mysql_store_result(db);
        MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
        if (row == nullptr) {
            if (result != nullptr) mysql_free_result(result);
            return false;
        }
        target = {};
        target.command_id = parse_u64(row[0]);
        target.order_id = parse_u64(row[1]);
        target.parent_id = parse_u64(row[2]);
        target.request_id = parse_u64(row[3]);
        target.idempotency_hash = parse_u64(row[4]);
        target.state = static_cast<CommandState>(parse_u32(row[5]));
        target.accepted_ts_ns = parse_i64(row[6]);
        mysql_free_result(result);
        return true;
    };
    const std::string duplicate_sql =
        "SELECT command_id,order_id,parent_id,request_id,idempotency_hash,state,created_ts_ns "
        "FROM trade_command WHERE command_id=" + sql_u64(command.command_id) +
        (command.idempotency_hash == 0 ? "" : " OR idempotency_hash=" + sql_u64(command.idempotency_hash)) +
        " LIMIT 1";
    if (mysql_query(db, duplicate_sql.c_str()) == 0) {
        MYSQL_RES* result = mysql_store_result(db);
        if (result != nullptr) {
            MYSQL_ROW row = mysql_fetch_row(result);
            if (row != nullptr) {
                CommandAck duplicate{};
                duplicate.command_id = parse_u64(row[0]);
                duplicate.order_id = parse_u64(row[1]);
                duplicate.parent_id = parse_u64(row[2]);
                duplicate.request_id = parse_u64(row[3]);
                duplicate.idempotency_hash = parse_u64(row[4]);
                duplicate.state = static_cast<CommandState>(parse_u32(row[5]));
                duplicate.accepted_ts_ns = parse_i64(row[6]);
                duplicate.duplicate = 1;
                mysql_free_result(result);
                ack = duplicate;
                if (existing_ack != nullptr) *existing_ack = duplicate;
                return kTmErrDuplicate;
            }
            mysql_free_result(result);
        }
    }
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    const std::string command_sql =
        "INSERT INTO trade_command(command_id,request_id,idempotency_hash,order_id,parent_id,command_kind,route,state,created_ts_ns) VALUES(" +
        sql_u64(command.command_id) + "," + sql_u64(command.request_id) + "," +
        (command.idempotency_hash == 0 ? "NULL" : sql_u64(command.idempotency_hash)) + "," +
        sql_u64(order.order_id) + "," + sql_u64(command.parent_id) + "," +
        sql_u64(static_cast<uint8_t>(command.kind)) + "," + sql_u64(static_cast<uint8_t>(command.route)) + "," +
        sql_u64(static_cast<uint8_t>(CommandState::kDispatchPending)) + "," + sql_i64(command.created_ts_ns) + ")";
    const std::string order_sql =
        "INSERT INTO trade_order(order_id,parent_id,client_order_id,cl_ord_id,acct_id,prod_id,symbol,order_kind,state,biz,side,order_type,price_e4,qty,filled_qty,avg_fill_price_e4,version,created_ts_ns,updated_ts_ns) VALUES(" +
        sql_u64(order.order_id) + "," + sql_u64(order.parent_id) + "," + sql_nullable_u64(order.client_order_id) + "," +
        sql_u64(order.cl_ord_id) + "," + sql_u64(order.acct_id) + "," + sql_u64(order.prod_id) + "," +
        sql_quote(db, order.symbol) + "," + sql_u64(static_cast<uint8_t>(order.kind)) + "," +
        sql_u64(static_cast<uint8_t>(order.state)) + "," + sql_u64(order.biz) + "," + sql_u64(order.side) + "," +
        sql_u64(order.type) + "," + sql_i64(order.price) + "," + sql_i64(order.qty) + "," + sql_i64(order.filled_qty) + "," +
        sql_i64(order.avg_fill_price) + "," + sql_u64(order.version) + "," + sql_i64(order.created_ts_ns) + "," +
        sql_i64(order.updated_ts_ns) + ") ON DUPLICATE KEY UPDATE order_id=order_id";
    const std::string outbox_sql =
        "INSERT INTO trade_command_outbox(outbox_id,command_id,order_id,request_id,route,msg_type,payload,state,attempts,last_error,next_attempt_ts_ns) VALUES(NULL," +
        sql_u64(command.command_id) + "," + sql_u64(order.order_id) + "," + sql_u64(command.request_id) + "," +
        sql_u64(static_cast<uint8_t>(outbox.route)) + "," + sql_u64(outbox.msg_type) + "," +
        sql_hex(outbox.payload.data(), outbox.payload_size) + "," + sql_u64(static_cast<uint8_t>(OutboxState::kPending)) + ",0,0," +
        sql_i64(outbox.next_attempt_ts_ns) + ")";
    if (!exec_sql(db, command_sql)) {
        const unsigned int code = mysql_errno(db);
        exec_sql(db, "ROLLBACK");
        if (code == 1062) {
            // Another API thread may have won the idempotency race after the
            // preflight SELECT. Re-read its committed ACK so callers never
            // receive a duplicate response with zero IDs.
            if (load_ack(command.command_id, ack) ||
                (command.idempotency_hash != 0 &&
                 mysql_query(db, ("SELECT command_id FROM trade_command WHERE idempotency_hash=" +
                                 sql_u64(command.idempotency_hash) + " LIMIT 1")
                                    .c_str()) == 0)) {
                if (ack.command_id != 0) {
                    ack.duplicate = 1;
                    if (existing_ack != nullptr) *existing_ack = ack;
                    return kTmErrDuplicate;
                }
                MYSQL_RES* result = mysql_store_result(db);
                MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
                const uint64_t existing_command_id = row == nullptr ? 0 : parse_u64(row[0]);
                if (result != nullptr) mysql_free_result(result);
                if (existing_command_id != 0 && load_ack(existing_command_id, ack)) {
                    ack.duplicate = 1;
                    if (existing_ack != nullptr) *existing_ack = ack;
                    return kTmErrDuplicate;
                }
            }
            return kTmErrConflict;
        }
        return kTmErrRepository;
    }
    if (!exec_sql(db, order_sql)) {
        const unsigned int code = mysql_errno(db);
        exec_sql(db, "ROLLBACK");
        return code == 1062 ? kTmErrConflict : kTmErrRepository;
    }
    if (!exec_sql(db, outbox_sql)) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (!exec_sql(db, "COMMIT")) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    ack.command_id = command.command_id;
    ack.order_id = order.order_id;
    ack.parent_id = command.parent_id;
    ack.request_id = command.request_id;
    ack.idempotency_hash = command.idempotency_hash;
    ack.state = CommandState::kDispatchPending;
    ack.accepted_ts_ns = command.created_ts_ns;
    if (existing_ack != nullptr) *existing_ack = {};
    return 0;
}

int MysqlTradeRepository::claim_outbox(int64_t now_ns, OutboxRecord& outbox)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    const std::string sql =
        "SELECT o.outbox_id,o.command_id,o.order_id,c.request_id,o.route,o.msg_type,o.state,o.attempts,o.last_error,o.next_attempt_ts_ns,o.payload "
        "FROM trade_command_outbox o JOIN trade_command c ON c.command_id=o.command_id "
        "WHERE (o.state IN (1,4) OR (o.state=2 AND o.next_attempt_ts_ns<=" + sql_i64(now_ns) + ")) AND "
        "o.next_attempt_ts_ns<=" + sql_i64(now_ns) +
        " ORDER BY outbox_id LIMIT 1 FOR UPDATE";
    if (mysql_query(db, sql.c_str()) != 0) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    MYSQL_RES* result = mysql_store_result(db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    if (row == nullptr) {
        if (result != nullptr) mysql_free_result(result);
        exec_sql(db, "COMMIT");
        return kTmErrNoData;
    }
    unsigned long* lengths = mysql_fetch_lengths(result);
    outbox = {};
    outbox.outbox_id = parse_u64(row[0]);
    outbox.command_id = parse_u64(row[1]);
    outbox.order_id = parse_u64(row[2]);
    outbox.request_id = parse_u64(row[3]);
    outbox.route = static_cast<TradeRoute>(parse_u32(row[4]));
    outbox.msg_type = static_cast<uint16_t>(parse_u32(row[5]));
    outbox.state = OutboxState::kDispatching;
    outbox.attempts = parse_u32(row[7]) + 1;
    outbox.last_error = parse_i32(row[8]);
    outbox.next_attempt_ts_ns = dispatch_lease_deadline(now_ns);
    const unsigned long payload_size = lengths == nullptr ? 0 : lengths[10];
    outbox.payload_size = static_cast<uint16_t>(std::min<unsigned long>(payload_size, kMaxOutboxPayload));
    if (row[10] != nullptr && outbox.payload_size != 0) std::memcpy(outbox.payload.data(), row[10], outbox.payload_size);
    mysql_free_result(result);
    const std::string update = "UPDATE trade_command_outbox SET state=2,attempts=" + sql_u64(outbox.attempts) +
                               ",next_attempt_ts_ns=" + sql_i64(outbox.next_attempt_ts_ns) +
                               " WHERE outbox_id=" + sql_u64(outbox.outbox_id);
    if (!exec_sql(db, update) || !exec_sql(db, "COMMIT")) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    return 0;
}

int MysqlTradeRepository::mark_outbox_dispatched(uint64_t outbox_id, int64_t now_ns)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!exec_sql(impl_->db, "START TRANSACTION")) return kTmErrRepository;
    const std::string sql = "UPDATE trade_command_outbox SET state=3,dispatched_ts_ns=" + sql_i64(now_ns) +
                            " WHERE outbox_id=" + sql_u64(outbox_id) + " AND state=2";
    if (!exec_sql(impl_->db, sql)) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (mysql_affected_rows(impl_->db) == 0) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrConflict;
    }
    const std::string command_sql = "UPDATE trade_command SET state=3 WHERE command_id=(SELECT command_id FROM trade_command_outbox WHERE outbox_id=" +
                                    sql_u64(outbox_id) + ")";
    if (!exec_sql(impl_->db, command_sql) || !exec_sql(impl_->db, "COMMIT")) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrRepository;
    }
    return 0;
}

int MysqlTradeRepository::mark_outbox_retry(uint64_t outbox_id, int error_code, int64_t next_attempt_ns)
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!exec_sql(impl_->db, "START TRANSACTION")) return kTmErrRepository;
    const std::string sql = "UPDATE trade_command_outbox SET state=4,last_error=" + sql_i64(error_code) +
                            ",next_attempt_ts_ns=" + sql_i64(next_attempt_ns) + " WHERE outbox_id=" + sql_u64(outbox_id) +
                            " AND state=2";
    if (!exec_sql(impl_->db, sql)) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (mysql_affected_rows(impl_->db) == 0) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrConflict;
    }
    const std::string command_sql = "UPDATE trade_command SET state=2 WHERE command_id=(SELECT command_id FROM trade_command_outbox WHERE outbox_id=" +
                                    sql_u64(outbox_id) + ")";
    if (!exec_sql(impl_->db, command_sql) || !exec_sql(impl_->db, "COMMIT")) {
        exec_sql(impl_->db, "ROLLBACK");
        return kTmErrRepository;
    }
    return 0;
}

int MysqlTradeRepository::append_order_event(const TradeOrderEvent& event, bool& applied_to_current)
{
    if (event.event_id == 0 || event.order_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    const std::string event_sql = "INSERT IGNORE INTO trade_order_event(event_id,order_id,parent_id,client_order_id,report_seq,version,event_kind,state,price_e4,qty,filled_qty,avg_fill_price_e4,ts_ns) VALUES(" +
                                  sql_u64(event.event_id) + "," + sql_u64(event.order_id) + "," + sql_u64(event.parent_id) + "," +
                                  sql_u64(event.client_order_id) + "," + sql_u64(event.report_seq) + "," + sql_u64(event.version) + "," +
                                  sql_u64(event.event_kind) + "," + sql_u64(static_cast<uint8_t>(event.state)) + "," + sql_i64(event.price) + "," +
                                  sql_i64(event.qty) + "," + sql_i64(event.filled_qty) + "," + sql_i64(event.avg_fill_price) + "," + sql_i64(event.ts_ns) + ")";
    if (!exec_sql(db, event_sql)) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (mysql_affected_rows(db) == 0) {
        exec_sql(db, "ROLLBACK");
        applied_to_current = false;
        return kTmErrDuplicate;
    }
    const std::string version_sql = "SELECT version FROM trade_order WHERE order_id=" + sql_u64(event.order_id) + " FOR UPDATE";
    if (mysql_query(db, version_sql.c_str()) != 0) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    MYSQL_RES* result = mysql_store_result(db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const uint64_t current_version = row == nullptr ? 0 : parse_u64(row[0]);
    if (result != nullptr) mysql_free_result(result);
    applied_to_current = event.version > current_version;
    if (row == nullptr) {
        const std::string insert = "INSERT INTO trade_order(order_id,parent_id,client_order_id,acct_id,symbol,order_kind,state,version,created_ts_ns,updated_ts_ns,filled_qty,avg_fill_price_e4,qty,price_e4) VALUES(" +
                                    sql_u64(event.order_id) + "," + sql_u64(event.parent_id) + "," + sql_nullable_u64(event.client_order_id) +
                                    ",0,''," + sql_u64(static_cast<uint8_t>(event.parent_id == event.order_id ? OrderKind::kParent : OrderKind::kOrdinary)) + "," +
                                    sql_u64(static_cast<uint8_t>(event.state)) + "," + sql_u64(event.version) + "," + sql_i64(event.ts_ns) + "," +
                                    sql_i64(event.ts_ns) + "," + sql_i64(event.filled_qty) + "," + sql_i64(event.avg_fill_price) + "," +
                                    sql_i64(event.qty) + "," + sql_i64(event.price) + ")";
        if (!exec_sql(db, insert)) {
            exec_sql(db, "ROLLBACK");
            return kTmErrRepository;
        }
    } else if (applied_to_current) {
        const std::string update = "UPDATE trade_order SET parent_id=IF(" + sql_u64(event.parent_id) + "=0,parent_id," + sql_u64(event.parent_id) +
                                   "),client_order_id=IF(" + sql_u64(event.client_order_id) + "=0,client_order_id," + sql_u64(event.client_order_id) +
                                   "),state=" + sql_u64(static_cast<uint8_t>(event.state)) + ",price_e4=" + sql_i64(event.price) + ",qty=" + sql_i64(event.qty) +
                                   ",filled_qty=" + sql_i64(event.filled_qty) + ",avg_fill_price_e4=" + sql_i64(event.avg_fill_price) + ",version=" + sql_u64(event.version) +
                                   ",updated_ts_ns=" + sql_i64(event.ts_ns) + " WHERE order_id=" + sql_u64(event.order_id);
        if (!exec_sql(db, update)) {
            exec_sql(db, "ROLLBACK");
            return kTmErrRepository;
        }
    }
    if (!exec_sql(db, "COMMIT")) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    return 0;
}

int MysqlTradeRepository::record_child_order(const wire::ChildOrderMsg& child, uint64_t event_id, bool& applied)
{
    if (event_id == 0 || child.client_order_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    TradeOrderEvent event{};
    event.event_id = event_id;
    event.order_id = child.client_order_id;
    event.parent_id = child.parent_id;
    event.client_order_id = child.client_order_id;
    event.version = 0;
    event.event_kind = 1;
    event.qty = child.qty;
    event.price = child.price;
    event.ts_ns = child.signal_ts_ns;
    const std::string event_sql = "INSERT IGNORE INTO trade_order_event(event_id,order_id,parent_id,client_order_id,event_kind,state,price_e4,qty,ts_ns) VALUES(" +
                                  sql_u64(event_id) + "," + sql_u64(event.order_id) + "," + sql_u64(event.parent_id) + "," + sql_u64(event.client_order_id) +
                                  ",1,1," + sql_i64(event.price) + "," + sql_i64(event.qty) + "," + sql_i64(event.ts_ns) + ")";
    if (!exec_sql(db, event_sql)) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (mysql_affected_rows(db) == 0) {
        exec_sql(db, "ROLLBACK");
        applied = false;
        return kTmErrDuplicate;
    }
    const std::string order_sql = "INSERT INTO trade_order(order_id,parent_id,client_order_id,acct_id,prod_id,symbol,order_kind,state,biz,side,order_type,price_e4,qty,version,created_ts_ns,updated_ts_ns) VALUES(" +
                                  sql_u64(child.client_order_id) + "," + sql_u64(child.parent_id) + "," + sql_u64(child.client_order_id) + "," +
                                  sql_u64(child.acct_id) + "," + sql_u64(child.prod_id) + "," + sql_quote(db, read_symbol(child.symbol, sizeof(child.symbol))) + "," +
                                  sql_u64(static_cast<uint8_t>(child.parent_id == 0 ? OrderKind::kOrdinary : OrderKind::kChild)) + ",1," +
                                  sql_u64(child.biz) + "," + sql_u64(child.side) + "," + sql_u64(child.type) + "," + sql_i64(child.price) + "," +
                                  sql_i64(child.qty) + ",0," + sql_i64(child.signal_ts_ns) + "," + sql_i64(child.signal_ts_ns) + ") ON DUPLICATE KEY UPDATE order_id=order_id";
    if (!exec_sql(db, order_sql) || !exec_sql(db, "COMMIT")) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    applied = true;
    return 0;
}

int MysqlTradeRepository::record_execution_report(const wire::ExecutionReport& report,
                                                   uint64_t event_id,
                                                   bool& applied)
{
    if (event_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    uint64_t order_id = report.client_order_id != 0 ? report.client_order_id : (report.cl_ord_id != 0 ? report.cl_ord_id : event_id);
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    // cl_ord_id is the gateway's physical order number and is distinct from
    // the manager's durable order_id. Resolve the existing manager row by the
    // stable client_order_id before falling back to cl_ord_id for reports that
    // arrive before the original order projection exists.
    if (report.client_order_id != 0) {
        const std::string lookup = "SELECT order_id FROM trade_order WHERE client_order_id=" +
                                   sql_u64(report.client_order_id) + " LIMIT 1 FOR UPDATE";
        if (mysql_query(db, lookup.c_str()) != 0) {
            exec_sql(db, "ROLLBACK");
            return kTmErrRepository;
        }
        MYSQL_RES* lookup_result = mysql_store_result(db);
        MYSQL_ROW lookup_row = lookup_result == nullptr ? nullptr : mysql_fetch_row(lookup_result);
        if (lookup_row != nullptr) order_id = parse_u64(lookup_row[0]);
        if (lookup_result != nullptr) mysql_free_result(lookup_result);
    }
    const uint64_t version = report.report_seq != 0 ? report.report_seq : event_id;
    const bool cancel_rejected = report.rpt_type == static_cast<uint8_t>(wire::RptType::kCancelRejected);
    // A cancel rejection is not a terminal order state.  It is possible for
    // recovery to see this report before the original order row (for example,
    // when the order snapshot was restored from a slower stream), so the
    // INSERT path must use the neutral pending state just like the in-memory
    // repository.  The UPDATE path below deliberately keeps the current state.
    const auto projected_state = cancel_rejected ? OrderState::kPending
                                                 : order_state_from_report(report.rpt_type, report.qty, report.filled_qty);
    const std::string event_sql = "INSERT IGNORE INTO trade_order_event(event_id,order_id,parent_id,client_order_id,report_seq,version,event_kind,state,price_e4,qty,filled_qty,avg_fill_price_e4,ts_ns) VALUES(" +
                                  sql_u64(event_id) + "," + sql_u64(order_id) + "," + sql_u64(report.parent_id) + "," + sql_u64(report.client_order_id) + "," +
                                  sql_u64(report.report_seq) + "," + sql_u64(version) + ",4," +
                                  sql_u64(static_cast<uint8_t>(projected_state)) + "," + sql_i64(report.price) + "," +
                                  sql_i64(report.qty) + "," + sql_i64(report.filled_qty) + "," + sql_i64(report.avg_fill_price) + "," + sql_i64(report.ts_ns) + ")";
    if (!exec_sql(db, event_sql)) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (mysql_affected_rows(db) == 0) {
        exec_sql(db, "ROLLBACK");
        applied = false;
        return kTmErrDuplicate;
    }
    const std::string version_sql = "SELECT version FROM trade_order WHERE order_id=" + sql_u64(order_id) + " FOR UPDATE";
    if (mysql_query(db, version_sql.c_str()) != 0) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    MYSQL_RES* version_result = mysql_store_result(db);
    MYSQL_ROW version_row = version_result == nullptr ? nullptr : mysql_fetch_row(version_result);
    const uint64_t current_version = version_row == nullptr ? 0 : parse_u64(version_row[0]);
    if (version_result != nullptr) mysql_free_result(version_result);
    applied = version > current_version;
    const std::string state_projection = cancel_rejected
                                             ? "state=state"
                                             : "state=IF(version<VALUES(version),IF(VALUES(state)=3 AND qty>0 AND VALUES(filled_qty)>=qty,4,VALUES(state)),state)";
    const std::string order_sql = "INSERT INTO trade_order(order_id,parent_id,client_order_id,cl_ord_id,acct_id,prod_id,symbol,order_kind,state,biz,side,price_e4,qty,filled_qty,avg_fill_price_e4,version,created_ts_ns,updated_ts_ns) VALUES(" +
                                  sql_u64(order_id) + "," + sql_u64(report.parent_id) + "," + sql_nullable_u64(report.client_order_id) + "," + sql_u64(report.cl_ord_id) + "," +
                                  sql_u64(report.acct_id) + "," + sql_u64(report.prod_id) + "," + sql_quote(db, read_symbol(report.symbol, sizeof(report.symbol))) + "," +
                                  sql_u64(static_cast<uint8_t>(report.parent_id == 0 ? OrderKind::kOrdinary : OrderKind::kChild)) + "," + sql_u64(static_cast<uint8_t>(projected_state)) + "," +
                                  sql_u64(report.biz) + "," + sql_u64(report.side) + "," + sql_i64(report.price) + "," + sql_i64(report.qty) + "," + sql_i64(report.filled_qty) + "," +
                                  sql_i64(report.avg_fill_price) + "," + sql_u64(version) + "," + sql_i64(report.ts_ns) + "," + sql_i64(report.ts_ns) + ") ON DUPLICATE KEY UPDATE " + state_projection + ",cl_ord_id=IF(version<VALUES(version) AND VALUES(cl_ord_id)<>0,VALUES(cl_ord_id),cl_ord_id),price_e4=IF(version<VALUES(version),VALUES(price_e4),price_e4),qty=IF(version<VALUES(version) AND (qty=0 OR VALUES(state)=2),VALUES(qty),qty),filled_qty=IF(version<VALUES(version),VALUES(filled_qty),filled_qty),avg_fill_price_e4=IF(version<VALUES(version),VALUES(avg_fill_price_e4),avg_fill_price_e4),version=GREATEST(version,VALUES(version)),updated_ts_ns=IF(version<VALUES(version),VALUES(updated_ts_ns),updated_ts_ns)";
    if (!exec_sql(db, order_sql)) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    if (report.rpt_type == static_cast<uint8_t>(wire::RptType::kFill)) {
        const uint64_t fill_id = report.fill_no != 0 ? report.fill_no : event_id;
        // The migration has a uniqueness key on (cl_ord_id, fill_no).  Some
        // venues omit fill_no, so use the event id for that column as well;
        // otherwise every fill without a broker number after the first one
        // would collide on (order, 0).
        const uint64_t fill_no = report.fill_no != 0 ? report.fill_no : fill_id;
        const std::string fill_sql = "INSERT IGNORE INTO trade_fill(fill_id,event_id,order_id,cl_ord_id,client_order_id,fill_no,acct_id,prod_id,symbol,side,price_e4,qty,fee_e4,ts_ns) VALUES(" +
                                     sql_u64(fill_id) + "," + sql_u64(event_id) + "," + sql_u64(order_id) + "," + sql_u64(report.cl_ord_id) + "," + sql_u64(report.client_order_id) + "," +
                                     sql_u64(fill_no) + "," + sql_u64(report.acct_id) + "," + sql_u64(report.prod_id) + "," + sql_quote(db, read_symbol(report.symbol, sizeof(report.symbol))) + "," +
                                     sql_u64(report.side) + "," + sql_i64(report.price) + "," + sql_i64(report.qty) + ",0," + sql_i64(report.ts_ns) + ")";
        if (!exec_sql(db, fill_sql)) {
            exec_sql(db, "ROLLBACK");
            return kTmErrRepository;
        }
    }
    if (!exec_sql(db, "COMMIT")) {
        exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    }
    return 0;
}

int MysqlTradeRepository::record_reservation_event(const wire::ResvEvent& event, uint64_t event_id, bool& applied)
{
    if (event_id == 0 || event.parent_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string sql = "INSERT IGNORE INTO trade_ledger_entry(event_id,parent_id,acct_id,prod_id,entry_kind,amount_e4,quantity,price_e4,ts_ns) VALUES(" +
                            sql_u64(event_id) + "," + sql_u64(event.parent_id) + ",0,0," +
                            sql_u64(event.kind) + "," + sql_i64(event.delta) + "," + sql_i64(event.balance) + ",0," + sql_i64(event.ts_ns) + ")";
    if (!exec_sql(impl_->db, sql)) return kTmErrRepository;
    applied = mysql_affected_rows(impl_->db) != 0;
    return applied ? 0 : kTmErrDuplicate;
}

size_t MysqlTradeRepository::command_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_command") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

size_t MysqlTradeRepository::outbox_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_command_outbox") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

size_t MysqlTradeRepository::pending_outbox_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_command_outbox WHERE state IN (1,4)") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

size_t MysqlTradeRepository::order_event_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_order_event") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

size_t MysqlTradeRepository::fill_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_fill") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

size_t MysqlTradeRepository::ledger_count() const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (mysql_query(impl_->db, "SELECT COUNT(*) FROM trade_ledger_entry") != 0) return 0;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    const size_t value = row == nullptr ? 0 : static_cast<size_t>(parse_u64(row[0]));
    if (result != nullptr) mysql_free_result(result);
    return value;
}

bool MysqlTradeRepository::get_order(uint64_t order_id, TradeOrder& order) const
{
    std::vector<TradeOrder> rows;
    if (list_orders(0, order_id, 1000, rows) != 0) return false;
    for (const auto& candidate : rows) {
        if (candidate.order_id == order_id) {
            order = candidate;
            return true;
        }
    }
    return false;
}

bool MysqlTradeRepository::get_command_ack(uint64_t command_id, CommandAck& ack) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string sql = "SELECT command_id,order_id,parent_id,request_id,idempotency_hash,state,created_ts_ns FROM trade_command WHERE command_id=" + sql_u64(command_id);
    if (mysql_query(impl_->db, sql.c_str()) != 0) return false;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    if (row == nullptr) {
        if (result != nullptr) mysql_free_result(result);
        return false;
    }
    ack = {};
    ack.command_id = parse_u64(row[0]);
    ack.order_id = parse_u64(row[1]);
    ack.parent_id = parse_u64(row[2]);
    ack.request_id = parse_u64(row[3]);
    ack.idempotency_hash = parse_u64(row[4]);
    ack.state = static_cast<CommandState>(parse_u32(row[5]));
    ack.accepted_ts_ns = parse_i64(row[6]);
    mysql_free_result(result);
    return true;
}

int MysqlTradeRepository::list_orders(uint64_t account_id,
                                       uint64_t parent_id,
                                       uint32_t limit,
                                       std::vector<TradeOrder>& orders) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    std::string sql = "SELECT order_id,parent_id,client_order_id,cl_ord_id,acct_id,prod_id,symbol,order_kind,state,biz,side,order_type,price_e4,qty,filled_qty,avg_fill_price_e4,version,created_ts_ns,updated_ts_ns FROM trade_order WHERE 1=1";
    if (account_id != 0) sql += " AND acct_id=" + sql_u64(account_id);
    if (parent_id != 0) sql += " AND (parent_id=" + sql_u64(parent_id) + " OR order_id=" + sql_u64(parent_id) + ")";
    sql += " ORDER BY updated_ts_ns,order_id LIMIT " + sql_u64(bounded_limit(limit));
    if (mysql_query(impl_->db, sql.c_str()) != 0) return kTmErrRepository;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    if (result == nullptr) return kTmErrRepository;
    orders.clear();
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(result)) != nullptr) {
        TradeOrder order{};
        order.order_id = parse_u64(row[0]); order.parent_id = parse_u64(row[1]); order.client_order_id = parse_u64(row[2]); order.cl_ord_id = parse_u64(row[3]);
        order.acct_id = parse_u32(row[4]); order.prod_id = parse_u32(row[5]); order.symbol = row[6] == nullptr ? "" : row[6];
        order.kind = static_cast<OrderKind>(parse_u32(row[7])); order.state = static_cast<OrderState>(parse_u32(row[8])); order.biz = static_cast<uint8_t>(parse_u32(row[9])); order.side = static_cast<uint8_t>(parse_u32(row[10])); order.type = static_cast<uint8_t>(parse_u32(row[11]));
        order.price = parse_i64(row[12]); order.qty = parse_i64(row[13]); order.filled_qty = parse_i64(row[14]); order.avg_fill_price = parse_i64(row[15]); order.version = parse_u64(row[16]); order.created_ts_ns = parse_i64(row[17]); order.updated_ts_ns = parse_i64(row[18]);
        orders.push_back(std::move(order));
    }
    mysql_free_result(result);
    return 0;
}

int MysqlTradeRepository::list_fills(uint64_t account_id,
                                      uint64_t order_id,
                                      uint32_t limit,
                                      std::vector<TradeFill>& fills) const
{
    return list_fills_range(account_id, order_id, 0, 0, limit, fills);
}

int MysqlTradeRepository::list_fills_range(uint64_t account_id,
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
    std::string sql = "SELECT fill_id,event_id,order_id,cl_ord_id,fill_no,acct_id,prod_id,symbol,side,price_e4,qty,fee_e4,ts_ns FROM trade_fill WHERE 1=1";
    if (account_id != 0) sql += " AND acct_id=" + sql_u64(account_id);
    if (order_id != 0) sql += " AND order_id=" + sql_u64(order_id);
    if (from_ts_ns != 0) sql += " AND ts_ns>=" + sql_i64(from_ts_ns);
    if (to_ts_ns != 0) sql += " AND ts_ns<" + sql_i64(to_ts_ns);
    sql += " ORDER BY ts_ns,fill_id LIMIT " + sql_u64(bounded_limit(limit));
    if (mysql_query(impl_->db, sql.c_str()) != 0) return kTmErrRepository;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    if (result == nullptr) return kTmErrRepository;
    fills.clear();
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(result)) != nullptr) {
        TradeFill fill{};
        fill.fill_id = parse_u64(row[0]); fill.event_id = parse_u64(row[1]); fill.order_id = parse_u64(row[2]); fill.cl_ord_id = parse_u64(row[3]); fill.fill_no = parse_u64(row[4]);
        fill.acct_id = parse_u32(row[5]); fill.prod_id = parse_u32(row[6]); fill.symbol = row[7] == nullptr ? "" : row[7]; fill.side = static_cast<uint8_t>(parse_u32(row[8])); fill.price = parse_i64(row[9]); fill.qty = parse_i64(row[10]); fill.fee = parse_i64(row[11]); fill.ts_ns = parse_i64(row[12]);
        fills.push_back(std::move(fill));
    }
    mysql_free_result(result);
    return 0;
}

int MysqlTradeRepository::list_positions(uint32_t account_id,
                                          uint32_t limit,
                                          std::vector<TradePositionSnapshot>& positions) const
{
    if (account_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string account = sql_u64(account_id);
    const std::string sql =
        "SELECT p.symbol,p.quantity,p.mark_price_e4,p.market_value_e4,a.created_ts_ns "
        "FROM position_snapshot_eod p "
        "JOIN account_snapshot_eod a ON a.acct_id=p.acct_id AND a.trading_day=p.trading_day AND a.version=p.version "
        "WHERE p.acct_id=" + account +
        " AND p.trading_day=(SELECT trading_day FROM account_snapshot_eod WHERE acct_id=" + account + " ORDER BY trading_day DESC,version DESC LIMIT 1) "
        " AND p.version=(SELECT version FROM account_snapshot_eod WHERE acct_id=" + account + " ORDER BY trading_day DESC,version DESC LIMIT 1) "
        "ORDER BY p.symbol LIMIT " + sql_u64(bounded_limit(limit));
    if (mysql_query(impl_->db, sql.c_str()) != 0) return kTmErrRepository;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    if (result == nullptr) return kTmErrRepository;
    positions.clear();
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(result)) != nullptr) {
        TradePositionSnapshot position{};
        position.acct_id = account_id;
        position.symbol = row[0] == nullptr ? "" : row[0];
        position.quantity = parse_i64(row[1]);
        position.available_quantity = position.quantity;
        position.mark_price_e4 = parse_i64(row[2]);
        position.market_value_e4 = parse_i64(row[3]);
        position.as_of_ts_ns = parse_i64(row[4]);
        positions.push_back(std::move(position));
    }
    mysql_free_result(result);
    return 0;
}

int MysqlTradeRepository::get_funds(uint32_t account_id, TradeFundsSnapshot& funds) const
{
    if (account_id == 0) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string sql =
        "SELECT cash_e4,position_value_e4,total_asset_e4,created_ts_ns "
        "FROM account_snapshot_eod WHERE acct_id=" + sql_u64(account_id) +
        " ORDER BY trading_day DESC,version DESC LIMIT 1";
    if (mysql_query(impl_->db, sql.c_str()) != 0) return kTmErrRepository;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    if (row == nullptr) {
        if (result != nullptr) mysql_free_result(result);
        return kTmErrNotFound;
    }
    funds = {};
    funds.acct_id = account_id;
    // The snapshot schema exposes cash, position value and total asset. It has
    // no frozen-cash column, so do not invent one; zero means unavailable in
    // this snapshot contract and is distinguished from a live intraday value
    // by as_of_ts_ns.
    funds.available_e4 = parse_i64(row[0]);
    funds.market_value_e4 = parse_i64(row[1]);
    funds.total_asset_e4 = parse_i64(row[2]);
    funds.as_of_ts_ns = parse_i64(row[3]);
    mysql_free_result(result);
    return 0;
}

int MysqlTradeRepository::get_margin_debt(uint32_t, TradeMarginDebtSnapshot&) const
{
    // No durable margin-debt table exists in the current schema. Returning
    // not-found makes the northbound API expose null instead of claiming a
    // zero balance from incomplete data.
    return kTmErrNotFound;
}

int MysqlTradeRepository::load_checkpoint(const std::string& stream_name,
                                          uint32_t source_id,
                                          StreamCheckpoint& checkpoint) const
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string sql = "SELECT stream_name,source_id,boot_id,last_seq,holes,updated_ts_ns FROM trade_manager_checkpoint WHERE stream_name=" +
                            sql_quote(impl_->db, stream_name) + " AND source_id=" + sql_u64(source_id);
    if (mysql_query(impl_->db, sql.c_str()) != 0) return kTmErrRepository;
    MYSQL_RES* result = mysql_store_result(impl_->db);
    MYSQL_ROW row = result == nullptr ? nullptr : mysql_fetch_row(result);
    if (row == nullptr) {
        if (result != nullptr) mysql_free_result(result);
        return kTmErrNotFound;
    }
    checkpoint = {};
    checkpoint.stream_name = row[0] == nullptr ? "" : row[0];
    checkpoint.source_id = parse_u32(row[1]);
    checkpoint.boot_id = parse_u64(row[2]);
    checkpoint.last_seq = parse_u64(row[3]);
    checkpoint.holes = parse_u64(row[4]);
    checkpoint.updated_ts_ns = parse_i64(row[5]);
    mysql_free_result(result);
    return 0;
}

int MysqlTradeRepository::save_checkpoint(const StreamCheckpoint& checkpoint)
{
    if (checkpoint.stream_name.empty()) return kTmErrInvalidArgument;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const std::string sql = "INSERT INTO trade_manager_checkpoint(stream_name,source_id,boot_id,last_seq,holes,updated_ts_ns) VALUES(" +
                            sql_quote(impl_->db, checkpoint.stream_name) + "," + sql_u64(checkpoint.source_id) + "," + sql_u64(checkpoint.boot_id) + "," +
                            sql_u64(checkpoint.last_seq) + "," + sql_u64(checkpoint.holes) + "," + sql_i64(checkpoint.updated_ts_ns) +
                            ") ON DUPLICATE KEY UPDATE boot_id=VALUES(boot_id),last_seq=VALUES(last_seq),holes=VALUES(holes),updated_ts_ns=VALUES(updated_ts_ns)";
    return exec_sql(impl_->db, sql) ? 0 : kTmErrRepository;
}

int MysqlTradeRepository::allocate_scoped_sequence(uint32_t account_id,
                                                   uint16_t date_days,
                                                   uint8_t id_namespace,
                                                   const std::string& idempotency_key,
                                                   uint32_t& sequence)
{
    if (account_id == 0 || id_namespace == 0 || idempotency_key.empty() || idempotency_key.size() > 191) {
        return kTmErrInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    MYSQL* db = impl_->db;
    if (!exec_sql(db, "START TRANSACTION")) return kTmErrRepository;
    const auto rollback = [&]() {
        (void)exec_sql(db, "ROLLBACK");
        return kTmErrRepository;
    };

    // First resolve the durable key mapping.  This path is intentionally
    // checked before touching the scope counter so retries do not consume a
    // second sequence number.
    const std::string key_sql =
        "SELECT sequence FROM trade_id_allocator_key WHERE acct_id=" + sql_u64(account_id) +
        " AND trading_day=" + sql_u64(date_days) + " AND id_namespace=" + sql_u64(id_namespace) +
        " AND idempotency_key=" + sql_quote(db, idempotency_key) + " FOR UPDATE";
    if (mysql_query(db, key_sql.c_str()) != 0) return rollback();
    MYSQL_RES* key_result = mysql_store_result(db);
    if (key_result == nullptr) return rollback();
    MYSQL_ROW key_row = mysql_fetch_row(key_result);
    if (key_row != nullptr) {
        const uint64_t value = parse_u64(key_row[0]);
        mysql_free_result(key_result);
        if (value == 0 || value > 0xFFFFFFFFULL || !exec_sql(db, "COMMIT")) return rollback();
        sequence = static_cast<uint32_t>(value);
        return 0;
    }
    mysql_free_result(key_result);

    const std::string scope_insert =
        "INSERT IGNORE INTO trade_id_allocator_scope(acct_id,trading_day,id_namespace,next_sequence) VALUES(" +
        sql_u64(account_id) + "," + sql_u64(date_days) + "," + sql_u64(id_namespace) + ",1)";
    if (!exec_sql(db, scope_insert)) return rollback();
    const std::string scope_select =
        "SELECT next_sequence FROM trade_id_allocator_scope WHERE acct_id=" + sql_u64(account_id) +
        " AND trading_day=" + sql_u64(date_days) + " AND id_namespace=" + sql_u64(id_namespace) + " FOR UPDATE";
    if (mysql_query(db, scope_select.c_str()) != 0) return rollback();
    MYSQL_RES* scope_result = mysql_store_result(db);
    MYSQL_ROW scope_row = scope_result == nullptr ? nullptr : mysql_fetch_row(scope_result);
    if (scope_row == nullptr) {
        if (scope_result != nullptr) mysql_free_result(scope_result);
        return rollback();
    }
    const uint64_t next = parse_u64(scope_row[0]);
    mysql_free_result(scope_result);
    if (next == 0 || next > 0xFFFFFFFFULL) return rollback();
    const std::string bump =
        "UPDATE trade_id_allocator_scope SET next_sequence=next_sequence+1 WHERE acct_id=" + sql_u64(account_id) +
        " AND trading_day=" + sql_u64(date_days) + " AND id_namespace=" + sql_u64(id_namespace);
    if (!exec_sql(db, bump)) return rollback();
    const std::string mapping =
        "INSERT INTO trade_id_allocator_key(acct_id,trading_day,id_namespace,idempotency_key,sequence) VALUES(" +
        sql_u64(account_id) + "," + sql_u64(date_days) + "," + sql_u64(id_namespace) + "," +
        sql_quote(db, idempotency_key) + "," + sql_u64(next) + ")";
    if (!exec_sql(db, mapping) || !exec_sql(db, "COMMIT")) return rollback();
    sequence = static_cast<uint32_t>(next);
    return 0;
}

#endif

}  // namespace lumin::trade_manager
