-- Small management/config projections that do not warrant a separate
-- relational model yet. Each key is replaced transactionally by the
-- admin-backend snapshot writer and hydrated on startup.
CREATE TABLE IF NOT EXISTS admin_runtime_config (
  config_key VARCHAR(64) PRIMARY KEY,
  payload_json JSON NOT NULL,
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6)
    ON UPDATE CURRENT_TIMESTAMP(6)
) ENGINE=InnoDB;
