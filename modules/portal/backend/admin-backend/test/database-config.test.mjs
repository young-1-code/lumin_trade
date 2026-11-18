import test from 'node:test';
import assert from 'node:assert/strict';
import { loadDatabaseConfig, redactDatabaseConfig } from '../src/database-config.mjs';

test('loads the repository legacy MySQL URL from config/env.toml', () => {
  const config = loadDatabaseConfig('../../../../config/env.toml');
  assert.deepEqual(redactDatabaseConfig(config), { host: '172.16.215.131', port: 3307, database: 'lumin_trade', user: 'root' });
  assert.equal(config.password, '888888');
});

test('supports the standard MySQL URL form', () => {
  const previous = process.env.ADMIN_DATABASE_URL;
  process.env.ADMIN_DATABASE_URL = 'mysql://user:password@127.0.0.1:3306/trade';
  try {
    assert.deepEqual(redactDatabaseConfig(loadDatabaseConfig('/does/not/exist.toml')), { host: '127.0.0.1', port: 3306, database: 'trade', user: 'user' });
  } finally {
    if (previous === undefined) delete process.env.ADMIN_DATABASE_URL;
    else process.env.ADMIN_DATABASE_URL = previous;
  }
});
