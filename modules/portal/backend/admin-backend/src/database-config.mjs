import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const moduleRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const repositoryRoot = path.resolve(moduleRoot, '../../../..');

function readTomlString(source, key) {
  const match = source.match(new RegExp(`(?:^|\\n)\\s*${key}\\s*=\\s*([\"'])(.*?)\\1`, 'm'));
  return match?.[2]?.trim() || null;
}

function normalizeMysqlUrl(raw) {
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
    // The repository's historical env.toml used:
    // mysql://user@password:host:port/database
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

export function databaseConfigPath(explicitPath = process.env.LUMIN_ENV_FILE) {
  const candidates = [
    explicitPath,
    path.resolve(process.cwd(), 'config/env.toml'),
    path.resolve(repositoryRoot, 'config/env.toml'),
  ].filter(Boolean);
  return candidates.find((candidate) => fs.existsSync(candidate)) || null;
}

export function loadDatabaseConfig(explicitPath = process.env.LUMIN_ENV_FILE) {
  const urlOverride = process.env.ADMIN_DATABASE_URL || process.env.DATABASE_URL;
  if (urlOverride) return normalizeMysqlUrl(urlOverride);
  const configPath = databaseConfigPath(explicitPath);
  if (!configPath) return null;
  try {
    const source = fs.readFileSync(configPath, 'utf8');
    return normalizeMysqlUrl(readTomlString(source, 'data_base'));
  } catch {
    return null;
  }
}

export function redactDatabaseConfig(config) {
  if (!config) return null;
  return { host: config.host, port: config.port, database: config.database, user: config.user };
}
