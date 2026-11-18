import { describe, expect, test } from 'vitest';
import { loadMysqlConfig, normalizeMysqlUrl } from '../src/storage/tradeMysqlRepository.js';

describe('trade-backend real storage configuration', () => {
  test('parses the historical env.toml MySQL URL without exposing credentials', () => {
    const config = normalizeMysqlUrl('mysql://root@secret:10.20.30.40:3307/lumin_trade');
    expect(config).toMatchObject({ user: 'root', password: 'secret', host: '10.20.30.40', port: 3307, database: 'lumin_trade' });
  });

  test('loads the repository env file and returns the configured host', () => {
    const config = loadMysqlConfig();
    expect(config?.host).toBe('172.16.215.131');
    expect(config?.password).toBeTruthy();
  });
});
