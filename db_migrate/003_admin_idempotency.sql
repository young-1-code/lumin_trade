-- Durable replay records for management write requests. The complete scoped
-- key is retained so a restarted API process returns the same response for a
-- retry; SHA-256 is the compact primary key and avoids oversized utf8mb4 keys.
CREATE TABLE IF NOT EXISTS idempotency_record (
  idempotency_hash CHAR(64) CHARACTER SET ascii NOT NULL,
  idempotency_key TEXT NOT NULL,
  response_json JSON NOT NULL,
  created_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6),
  updated_at TIMESTAMP(6) NOT NULL DEFAULT CURRENT_TIMESTAMP(6) ON UPDATE CURRENT_TIMESTAMP(6),
  PRIMARY KEY (idempotency_hash)
) ENGINE=InnoDB;
