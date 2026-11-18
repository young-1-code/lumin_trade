-- admin-backend management domain, MySQL 8.
-- Trading facts (orders/fills/ledger/settlement) belong to trade-manager.
-- Runtime account state belongs to trade_gateway/Redis.

CREATE TABLE IF NOT EXISTS admin_user (
  id VARCHAR(64) PRIMARY KEY,
  role VARCHAR(32) NOT NULL,
  password_hash VARCHAR(512) NOT NULL,
  totp VARCHAR(128) NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  password_change_required TINYINT(1) NOT NULL DEFAULT 0,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  last_login_at TIMESTAMP(6) NULL
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS product (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  type VARCHAR(64) NOT NULL,
  nav_value DECIMAL(28, 10) NOT NULL DEFAULT 0,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS strategy (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS strategy_product (
  strategy_id VARCHAR(64) NOT NULL,
  product_id VARCHAR(64) NOT NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  PRIMARY KEY (strategy_id, product_id),
  CONSTRAINT fk_strategy_product_strategy FOREIGN KEY (strategy_id) REFERENCES strategy (id),
  CONSTRAINT fk_strategy_product_product FOREIGN KEY (product_id) REFERENCES product (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trading_account (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  product_id VARCHAR(64) NULL,
  permissions_json JSON NOT NULL,
  strategy_ids_json JSON NOT NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  lifecycle_status VARCHAR(32) NOT NULL DEFAULT 'active',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  KEY idx_trading_account_product (product_id),
  CONSTRAINT fk_trading_account_product FOREIGN KEY (product_id) REFERENCES product (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS broker_template (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  broker_type VARCHAR(32) NOT NULL,
  protocol_version VARCHAR(64) NOT NULL,
  front_ref VARCHAR(512) NULL,
  secret_ref VARCHAR(512) NULL,
  public_config_json JSON NOT NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS connection_config (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  template_id VARCHAR(64) NOT NULL,
  broker_type VARCHAR(32) NULL,
  secret_ref VARCHAR(512) NULL,
  public_config_json JSON NOT NULL,
  version BIGINT NOT NULL DEFAULT 1,
  state VARCHAR(32) NOT NULL DEFAULT 'DRAFT',
  proposer_id VARCHAR(64) NULL,
  reviewer_id VARCHAR(64) NULL,
  reviewed_at TIMESTAMP(6) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  KEY idx_connection_config_template (template_id),
  CONSTRAINT fk_connection_config_template FOREIGN KEY (template_id) REFERENCES broker_template (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS fund_account (
  id VARCHAR(64) PRIMARY KEY,
  name VARCHAR(128) NOT NULL,
  product_id VARCHAR(64) NULL,
  account_no_ciphertext VARBINARY(512) NULL,
  account_no_masked VARCHAR(64) NULL,
  broker_type VARCHAR(32) NOT NULL,
  template_id VARCHAR(64) NULL,
  connection_config_id VARCHAR(64) NULL,
  permissions_json JSON NOT NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'ok',
  lifecycle_status VARCHAR(32) NOT NULL DEFAULT 'active',
  connection_state VARCHAR(32) NOT NULL DEFAULT 'DISCONNECTED',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  KEY idx_fund_account_product (product_id),
  KEY idx_fund_account_connection (connection_config_id),
  CONSTRAINT fk_fund_account_product FOREIGN KEY (product_id) REFERENCES product (id),
  CONSTRAINT fk_fund_account_template FOREIGN KEY (template_id) REFERENCES broker_template (id),
  CONSTRAINT fk_fund_account_connection FOREIGN KEY (connection_config_id) REFERENCES connection_config (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS trading_account_fund (
  trading_account_id VARCHAR(64) NOT NULL,
  fund_account_id VARCHAR(64) NOT NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  PRIMARY KEY (trading_account_id, fund_account_id),
  CONSTRAINT fk_trading_account_fund_trading FOREIGN KEY (trading_account_id) REFERENCES trading_account (id),
  CONSTRAINT fk_trading_account_fund_fund FOREIGN KEY (fund_account_id) REFERENCES fund_account (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS account_binding (
  id VARCHAR(64) PRIMARY KEY,
  account_type VARCHAR(16) NOT NULL,
  account_id VARCHAR(64) NOT NULL,
  product_id VARCHAR(64) NULL,
  strategy_id VARCHAR(64) NULL,
  status VARCHAR(32) NOT NULL DEFAULT 'active',
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  UNIQUE KEY uq_account_binding (account_type, account_id, product_id, strategy_id, status),
  KEY idx_account_binding_product (product_id),
  KEY idx_account_binding_strategy (strategy_id),
  CONSTRAINT fk_account_binding_product FOREIGN KEY (product_id) REFERENCES product (id),
  CONSTRAINT fk_account_binding_strategy FOREIGN KEY (strategy_id) REFERENCES strategy (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS account_action (
  id CHAR(36) PRIMARY KEY,
  account_type VARCHAR(16) NOT NULL,
  account_id VARCHAR(64) NOT NULL,
  action VARCHAR(32) NOT NULL,
  state VARCHAR(32) NOT NULL,
  command_id CHAR(36) NULL,
  actor_id VARCHAR(64) NULL,
  reviewer_id VARCHAR(64) NULL,
  reason VARCHAR(512) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  KEY idx_account_action_account (account_type, account_id, created_at)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS account_opening_request (
  id VARCHAR(64) PRIMARY KEY,
  account_type VARCHAR(16) NOT NULL,
  applicant_name VARCHAR(128) NOT NULL,
  name VARCHAR(128) NULL,
  account_id VARCHAR(64) NULL,
  product_id VARCHAR(64) NULL,
  broker_type VARCHAR(32) NOT NULL,
  template_id VARCHAR(64) NULL,
  connection_config_id VARCHAR(64) NULL,
  account_no_ciphertext VARBINARY(512) NULL,
  account_no_masked VARCHAR(64) NULL,
  permissions_json JSON NOT NULL,
  state VARCHAR(32) NOT NULL,
  requested_by VARCHAR(64) NOT NULL,
  reviewer_id VARCHAR(64) NULL,
  requested_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  reviewed_at TIMESTAMP(6) NULL,
  review_reason VARCHAR(512) NULL,
  reason VARCHAR(512) NULL,
  credentials_ref VARCHAR(512) NULL,
  connection_state VARCHAR(32) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  KEY idx_opening_request_state (state),
  KEY idx_opening_request_product (product_id),
  CONSTRAINT fk_opening_request_product FOREIGN KEY (product_id) REFERENCES product (id),
  CONSTRAINT fk_opening_request_template FOREIGN KEY (template_id) REFERENCES broker_template (id),
  CONSTRAINT fk_opening_request_connection FOREIGN KEY (connection_config_id) REFERENCES connection_config (id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS approval_record (
  id CHAR(36) PRIMARY KEY,
  target_type VARCHAR(64) NOT NULL,
  target_id VARCHAR(64) NOT NULL,
  action VARCHAR(32) NOT NULL,
  state VARCHAR(32) NOT NULL,
  actor_id VARCHAR(64) NULL,
  reviewer_id VARCHAR(64) NULL,
  reason VARCHAR(512) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  KEY idx_approval_target (target_type, target_id),
  KEY idx_approval_state (state)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS config_version (
  id VARCHAR(128) PRIMARY KEY,
  config_type VARCHAR(64) NOT NULL,
  version BIGINT NOT NULL,
  state VARCHAR(32) NOT NULL,
  payload_json JSON NOT NULL,
  proposer_id VARCHAR(64) NULL,
  reviewer_id VARCHAR(64) NULL,
  reviewed_at TIMESTAMP(6) NULL,
  published_at TIMESTAMP(6) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  UNIQUE KEY uq_config_version (config_type, version),
  KEY idx_config_version_state (config_type, state)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS dispatch_record (
  id CHAR(36) PRIMARY KEY,
  config_type VARCHAR(64) NOT NULL,
  version VARCHAR(128) NOT NULL,
  target VARCHAR(128) NOT NULL,
  state VARCHAR(32) NOT NULL,
  latency_ms BIGINT NULL,
  error_code VARCHAR(64) NULL,
  time TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  KEY idx_dispatch_state (state, time)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS outbox_event (
  id CHAR(36) PRIMARY KEY,
  event_type VARCHAR(96) NOT NULL,
  aggregate_type VARCHAR(64) NOT NULL,
  aggregate_id VARCHAR(128) NOT NULL,
  actor_id VARCHAR(64) NULL,
  payload_json JSON NOT NULL,
  state VARCHAR(32) NOT NULL DEFAULT 'PENDING',
  attempts INT NOT NULL DEFAULT 0,
  next_attempt_at TIMESTAMP(6) NULL,
  published_at TIMESTAMP(6) NULL,
  last_error VARCHAR(1024) NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  KEY idx_outbox_pending (state, next_attempt_at, created_at),
  KEY idx_outbox_aggregate (aggregate_type, aggregate_id)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS audit_event (
  id CHAR(36) PRIMARY KEY,
  trace_id VARCHAR(128) NULL,
  actor_id VARCHAR(64) NULL,
  actor_role VARCHAR(32) NULL,
  source_ip VARCHAR(64) NULL,
  action VARCHAR(128) NOT NULL,
  target_type VARCHAR(64) NULL,
  target_id VARCHAR(128) NULL,
  result VARCHAR(64) NOT NULL,
  before_json JSON NULL,
  after_json JSON NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  KEY idx_audit_target (target_type, target_id, created_at),
  KEY idx_audit_actor_time (actor_id, created_at)
) ENGINE=InnoDB;
