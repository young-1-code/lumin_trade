-- trade-manager V1 基础事实表。
-- 金额/价格/数量使用定点整数，时间使用 UTC epoch nanoseconds；事实表只追加，
-- 当前订单由 version 单调投影。生产环境按交易日或月份对大表分区。

CREATE TABLE IF NOT EXISTS trade_command (
    command_id BIGINT UNSIGNED NOT NULL,
    request_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    idempotency_hash BIGINT UNSIGNED NULL,
    order_id BIGINT UNSIGNED NOT NULL,
    parent_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    command_kind TINYINT UNSIGNED NOT NULL,
    route TINYINT UNSIGNED NOT NULL,
    state TINYINT UNSIGNED NOT NULL,
    created_ts_ns BIGINT NOT NULL,
    PRIMARY KEY (command_id),
    UNIQUE KEY uk_trade_command_idempotency (idempotency_hash),
    KEY ix_trade_command_order (order_id),
    KEY ix_trade_command_parent (parent_id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_command_outbox (
    outbox_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    command_id BIGINT UNSIGNED NOT NULL,
    order_id BIGINT UNSIGNED NOT NULL,
    request_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    route TINYINT UNSIGNED NOT NULL,
    msg_type SMALLINT UNSIGNED NOT NULL,
    payload VARBINARY(256) NOT NULL,
    state TINYINT UNSIGNED NOT NULL,
    attempts INT UNSIGNED NOT NULL DEFAULT 0,
    last_error INT NOT NULL DEFAULT 0,
    next_attempt_ts_ns BIGINT NOT NULL DEFAULT 0,
    dispatched_ts_ns BIGINT NULL,
    PRIMARY KEY (outbox_id),
    UNIQUE KEY uk_trade_outbox_command (command_id),
    KEY ix_trade_outbox_ready (state, next_attempt_ts_ns),
    CONSTRAINT fk_trade_outbox_command FOREIGN KEY (command_id) REFERENCES trade_command (command_id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_order (
    order_id BIGINT UNSIGNED NOT NULL,
    parent_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    -- 普通/子单写真实引用；母单/T0 没有 client_order_id 时写 NULL，保持唯一键可用。
    client_order_id BIGINT UNSIGNED NULL,
    cl_ord_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    acct_id INT UNSIGNED NOT NULL,
    prod_id INT UNSIGNED NOT NULL DEFAULT 0,
    symbol VARCHAR(32) NOT NULL,
    order_kind TINYINT UNSIGNED NOT NULL,
    state TINYINT UNSIGNED NOT NULL,
    biz TINYINT UNSIGNED NOT NULL DEFAULT 0,
    side TINYINT UNSIGNED NOT NULL DEFAULT 0,
    order_type TINYINT UNSIGNED NOT NULL DEFAULT 0,
    price_e4 BIGINT NOT NULL DEFAULT 0,
    qty BIGINT NOT NULL DEFAULT 0,
    filled_qty BIGINT NOT NULL DEFAULT 0,
    avg_fill_price_e4 BIGINT NOT NULL DEFAULT 0,
    version BIGINT UNSIGNED NOT NULL DEFAULT 0,
    created_ts_ns BIGINT NOT NULL,
    updated_ts_ns BIGINT NOT NULL,
    PRIMARY KEY (order_id),
    UNIQUE KEY uk_trade_order_client (client_order_id),
    KEY ix_trade_order_parent (parent_id),
    KEY ix_trade_order_account_day (acct_id, updated_ts_ns)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_order_event (
    event_id BIGINT UNSIGNED NOT NULL,
    order_id BIGINT UNSIGNED NOT NULL,
    parent_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    client_order_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    report_seq BIGINT UNSIGNED NOT NULL DEFAULT 0,
    version BIGINT UNSIGNED NOT NULL DEFAULT 0,
    event_kind TINYINT UNSIGNED NOT NULL,
    state TINYINT UNSIGNED NOT NULL,
    price_e4 BIGINT NOT NULL DEFAULT 0,
    qty BIGINT NOT NULL DEFAULT 0,
    filled_qty BIGINT NOT NULL DEFAULT 0,
    avg_fill_price_e4 BIGINT NOT NULL DEFAULT 0,
    ts_ns BIGINT NOT NULL,
    PRIMARY KEY (event_id),
    KEY ix_trade_order_event_order (order_id, version)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_fill (
    fill_id BIGINT UNSIGNED NOT NULL,
    event_id BIGINT UNSIGNED NOT NULL,
    order_id BIGINT UNSIGNED NOT NULL,
    cl_ord_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    client_order_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    fill_no BIGINT UNSIGNED NOT NULL DEFAULT 0,
    acct_id INT UNSIGNED NOT NULL,
    prod_id INT UNSIGNED NOT NULL DEFAULT 0,
    symbol VARCHAR(32) NOT NULL,
    side TINYINT UNSIGNED NOT NULL DEFAULT 0,
    price_e4 BIGINT NOT NULL,
    qty BIGINT NOT NULL,
    fee_e4 BIGINT NOT NULL DEFAULT 0,
    ts_ns BIGINT NOT NULL,
    PRIMARY KEY (fill_id),
    UNIQUE KEY uk_trade_fill_event (event_id),
    UNIQUE KEY uk_trade_fill_broker_no (cl_ord_id, fill_no),
    KEY ix_trade_fill_account_time (acct_id, ts_ns)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_ledger_entry (
    entry_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
    event_id BIGINT UNSIGNED NOT NULL,
    order_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    parent_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    acct_id INT UNSIGNED NOT NULL,
    prod_id INT UNSIGNED NOT NULL DEFAULT 0,
    entry_kind TINYINT UNSIGNED NOT NULL,
    amount_e4 BIGINT NOT NULL DEFAULT 0,
    quantity BIGINT NOT NULL DEFAULT 0,
    price_e4 BIGINT NOT NULL DEFAULT 0,
    ts_ns BIGINT NOT NULL,
    PRIMARY KEY (entry_id),
    UNIQUE KEY uk_trade_ledger_event_kind (event_id, entry_kind),
    KEY ix_trade_ledger_account_time (acct_id, ts_ns)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trade_manager_checkpoint (
    stream_name VARCHAR(64) NOT NULL,
    source_id INT UNSIGNED NOT NULL,
    boot_id BIGINT UNSIGNED NOT NULL DEFAULT 0,
    last_seq BIGINT UNSIGNED NOT NULL DEFAULT 0,
    holes BIGINT UNSIGNED NOT NULL DEFAULT 0,
    updated_ts_ns BIGINT NOT NULL,
    PRIMARY KEY (stream_name, source_id)
) ENGINE=InnoDB;
