import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import type { Account, CodeInfo } from '../domain/types.js';
import type { AuthUser } from '../auth/authService.js';

export interface MysqlConfig {
  uri: string;
  user: string;
  password: string;
  host: string;
  port: number;
  database: string;
}

export interface TradeMysqlSnapshot {
  accounts: Account[];
  users: AuthUser[];
  /** Optional instrument metadata table; an empty result keeps the static
   * reference catalog as a compatibility fallback for order validation. */
  codes: CodeInfo[];
}

type Pool = {
  execute(sql: string, values?: unknown[]): Promise<[unknown[], unknown]>;
  query(sql: string): Promise<[unknown[], unknown]>;
  end(): Promise<void>;
};

type MysqlModule = {
  createPool(options: Record<string, unknown>): Pool;
};

const repositoryRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../../../../');

function parseTomlValue(raw: string): string | number | boolean {
  const value = raw.replace(/\s+#.*$/, '').trim();
  if (value.startsWith('"') && value.endsWith('"')) return value.slice(1, -1);
  if (value === 'true' || value === 'false') return value === 'true';
  const number = Number(value);
  return Number.isFinite(number) ? number : value;
}

function readTomlString(source: string, key: string): string | null {
  for (const line of source.split(/\r?\n/)) {
    const match = line.match(new RegExp(`^\\s*${key}\\s*=\\s*["']([^"']*)["']`));
    if (match) return match[1].trim();
  }
  return null;
}

export function normalizeMysqlUrl(raw: string | undefined): MysqlConfig | null {
  if (!raw) return null;
  const value = String(raw).trim();
  try {
    const url = new URL(value);
    if (url.protocol !== 'mysql:') return null;
    return {
      uri: value,
      user: decodeURIComponent(url.username || 'root'),
      password: decodeURIComponent(url.password || ''),
      host: url.hostname,
      port: Number(url.port || 3306),
      database: decodeURIComponent(url.pathname.replace(/^\//, '')),
    };
  } catch {
    // Historical env.toml format: mysql://user@password:host:port/database
    const legacy = value.match(/^mysql:\/\/([^@/:]+)@([^:]+):([^:]+):(\d+)\/([^/?#]+)$/);
    if (!legacy) return null;
    return {
      uri: value,
      user: decodeURIComponent(legacy[1]),
      password: decodeURIComponent(legacy[2]),
      host: legacy[3],
      port: Number(legacy[4]),
      database: decodeURIComponent(legacy[5]),
    };
  }
}

export function loadMysqlConfig(explicitPath = process.env.LUMIN_ENV_FILE): MysqlConfig | null {
  const override = process.env.TRADE_DATABASE_URL || process.env.DATABASE_URL;
  if (override) return normalizeMysqlUrl(override);
  const candidates = [
    explicitPath && (path.isAbsolute(explicitPath) ? explicitPath : path.resolve(repositoryRoot, explicitPath)),
    path.resolve(process.cwd(), 'config/env.toml'),
    path.resolve(repositoryRoot, 'config/env.toml'),
  ].filter((item): item is string => Boolean(item));
  const configPath = candidates.find((item) => fs.existsSync(item));
  if (!configPath) return null;
  const source = fs.readFileSync(configPath, 'utf8');
  return normalizeMysqlUrl(readTomlString(source, 'data_base') ?? undefined);
}

export function redactMysqlConfig(config: MysqlConfig | null): Record<string, unknown> | null {
  if (!config) return null;
  return { host: config.host, port: config.port, database: config.database, user: config.user };
}

function jsonValue(value: unknown, fallback: unknown): unknown {
  if (typeof value !== 'string') return value ?? fallback;
  try { return JSON.parse(value); } catch { return fallback; }
}

function accountType(permissions: string[], brokerType: string): Account['type'] {
  if (brokerType.toUpperCase().includes('CTP') || permissions.includes('期货')) return 'future';
  if (permissions.includes('两融') && !permissions.includes('现货')) return 'margin';
  return 'cash';
}

function bizType(type: Account['type']): Account['bizType'] {
  return type === 'future' ? 'future' : type === 'margin' ? 'margin' : 'spot';
}

async function loadMysql(): Promise<MysqlModule> {
  // Keep mysql2 optional for the in-memory unit-test package. Production
  // installs it alongside admin-backend; dynamic loading lets tests run
  // without opening a database connection.
  const importer = Function('specifier', 'return import(specifier)') as (specifier: string) => Promise<MysqlModule>;
  try {
    return await importer('mysql2/promise');
  } catch (error) {
    throw new Error(`缺少 mysql2 依赖，无法启用 trade-backend 数据库模式：${String(error)}`);
  }
}

export async function createTradeMysqlRepository(config = loadMysqlConfig()): Promise<{
  config: Record<string, unknown> | null;
  snapshot(): Promise<TradeMysqlSnapshot>;
  ping(): Promise<void>;
  close(): Promise<void>;
}> {
  if (!config) throw new Error('没有找到有效的 MySQL 配置，请检查 config/env.toml 的 data_base');
  const mysql = await loadMysql();
  const pool = mysql.createPool({
    host: config.host,
    port: config.port,
    user: config.user,
    password: config.password,
    database: config.database,
    waitForConnections: true,
    connectionLimit: Number(process.env.TRADE_MYSQL_POOL_SIZE || 8),
    connectTimeout: Number(process.env.TRADE_MYSQL_CONNECT_TIMEOUT_MS || 5000),
    enableKeepAlive: true,
    timezone: 'Z',
    charset: 'utf8mb4',
  });
  const query = async (sql: string): Promise<Record<string, unknown>[]> => {
    const [rows] = await pool.query(sql);
    return Array.isArray(rows) ? rows as Record<string, unknown>[] : [];
  };
  const optionalTableQuery = async (sql: string, table: string): Promise<{ rows: Record<string, unknown>[]; missing: boolean }> => {
    try {
      return { rows: await query(sql), missing: false };
    } catch (error) {
      // Older installations may not have optional projection tables yet. Any
      // other database failure must stop startup rather than silently
      // widening account access or serving an incomplete snapshot.
      const code = typeof error === 'object' && error !== null && 'code' in error
        ? String((error as { code?: unknown }).code)
        : '';
      const errno = typeof error === 'object' && error !== null && 'errno' in error
        ? Number((error as { errno?: unknown }).errno)
        : 0;
      if (code === 'ER_NO_SUCH_TABLE' || errno === 1146) return { rows: [], missing: true };
      throw new Error(`failed to read optional table ${table}: ${error instanceof Error ? error.message : String(error)}`);
    }
  };
  return {
    config: redactMysqlConfig(config),
    async ping() {
      await pool.query('SELECT 1 AS ok');
    },
    async snapshot(): Promise<TradeMysqlSnapshot> {
      const [fundRows, userRows, codeResult, bindingResult] = await Promise.all([
        query(`SELECT id, name, broker_type, permissions_json, status, lifecycle_status
               FROM fund_account WHERE status <> 'disabled' AND lifecycle_status <> 'disabled'
               ORDER BY id`),
        query(`SELECT id, role, password_hash, totp, status, created_at, last_login_at
               FROM admin_user WHERE status <> 'disabled' ORDER BY id`),
        optionalTableQuery('SELECT code, name, market, lot_size FROM instrument ORDER BY code', 'instrument'),
        optionalTableQuery('SELECT user_id, account_id FROM trade_user_account WHERE status = \'active\'', 'trade_user_account'),
      ]);
      const codeRows = codeResult.rows;
      const bindingRows = bindingResult.rows;
      const accounts = fundRows.map((row) => {
        const permissionValue = jsonValue(row.permissions_json, []);
        const permissions = (Array.isArray(permissionValue) ? permissionValue : []).map(String);
        const type = accountType(permissions, String(row.broker_type ?? ''));
        return {
          acctId: String(row.id),
          name: String(row.name ?? row.id),
          type,
          bizType: bizType(type),
        } satisfies Account;
      });
      const accountById = new Map(accounts.map((item) => [item.acctId, item]));
      const explicitBindings = new Map<string, Set<string>>();
      for (const row of bindingRows) {
        const userId = String(row.user_id ?? '');
        const accountId = String(row.account_id ?? '');
        if (userId && accountById.has(accountId)) {
          const set = explicitBindings.get(userId) ?? new Set<string>();
          set.add(accountId);
          explicitBindings.set(userId, set);
        }
      }
      const users = userRows.map((row): AuthUser => {
        const id = String(row.id);
        const allowed = explicitBindings.get(id);
        // Only installations where the mapping table is genuinely absent use
        // the legacy all-account fallback. An existing table with no row for
        // this user means no accounts are authorized (fail closed).
        const userAccounts = bindingResult.missing
          ? accounts
          : accounts.filter((account) => allowed?.has(account.acctId) ?? false);
        return {
          username: id,
          userId: id,
          role: String(row.role ?? 'trader'),
          passwordHash: String(row.password_hash ?? ''),
          totp: String(row.totp ?? '000000'),
          status: String(row.status ?? 'active'),
          accounts: userAccounts,
        };
      });
      const codes = codeRows
        .filter((row) => row.code && row.name)
        .map((row) => ({
          code: String(row.code),
          name: String(row.name),
          market: String(row.market ?? 'SH') as CodeInfo['market'],
          lotSize: Number(row.lot_size ?? 100),
        }));
      return { accounts, users, codes };
    },
    async close() { await pool.end(); },
  };
}
