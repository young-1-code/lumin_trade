import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { loadDatabaseConfig, redactDatabaseConfig } from '../src/database-config.mjs';

test('loads a legacy MySQL URL from an explicit env fixture', () => {
  const previousAdminUrl = process.env.ADMIN_DATABASE_URL;
  const previousDatabaseUrl = process.env.DATABASE_URL;
  const fixtureDir = fs.mkdtempSync(path.join(os.tmpdir(), 'lumin-admin-db-'));
  const fixture = path.join(fixtureDir, 'env.toml');
  fs.writeFileSync(fixture, 'data_base = "mysql://root@secret:127.0.0.1:3307/lumin_trade_fixture"\n');
  delete process.env.ADMIN_DATABASE_URL;
  delete process.env.DATABASE_URL;
  try {
    const config = loadDatabaseConfig(fixture);
    assert.deepEqual(redactDatabaseConfig(config), { host: '127.0.0.1', port: 3307, database: 'lumin_trade_fixture', user: 'root' });
    assert.equal(config.password, 'secret');
  } finally {
    if (previousAdminUrl === undefined) delete process.env.ADMIN_DATABASE_URL;
    else process.env.ADMIN_DATABASE_URL = previousAdminUrl;
    if (previousDatabaseUrl === undefined) delete process.env.DATABASE_URL;
    else process.env.DATABASE_URL = previousDatabaseUrl;
    fs.rmSync(fixtureDir, { recursive: true, force: true });
  }
});

test('supports the standard MySQL URL form', () => {
  const previous = process.env.ADMIN_DATABASE_URL;
  const previousDatabaseUrl = process.env.DATABASE_URL;
  process.env.ADMIN_DATABASE_URL = 'mysql://user:password@127.0.0.1:3306/trade';
  delete process.env.DATABASE_URL;
  try {
    assert.deepEqual(redactDatabaseConfig(loadDatabaseConfig('/does/not/exist.toml')), { host: '127.0.0.1', port: 3306, database: 'trade', user: 'user' });
  } finally {
    if (previous === undefined) delete process.env.ADMIN_DATABASE_URL;
    else process.env.ADMIN_DATABASE_URL = previous;
    if (previousDatabaseUrl === undefined) delete process.env.DATABASE_URL;
    else process.env.DATABASE_URL = previousDatabaseUrl;
  }
});
