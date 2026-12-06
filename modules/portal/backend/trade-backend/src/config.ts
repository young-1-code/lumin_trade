import { readFileSync } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export interface TradeBackendConfig {
  host: string;
  port: number;
  serve_frontend: boolean;
  frontend_dist_dir: string;
  api_mode: string;
  env_file: string;
  storage_mode: string;
  require_real_data: boolean;
  market_replay: boolean;
  kline_service_url: string;
  market_replay_interval_ms: number;
  trade_manager_grpc_addr: string;
  trade_manager_grpc_token: string;
  trade_manager_grpc_tls_ca_file: string;
  trade_manager_grpc_tls_cert_file: string;
  trade_manager_grpc_tls_key_file: string;
  query_gateway_grpc_addr: string;
  query_gateway_grpc_token: string;
  query_gateway_grpc_tls_ca_file: string;
  query_gateway_grpc_tls_cert_file: string;
  query_gateway_grpc_tls_key_file: string;
}

function parseValue(raw: string): string | number | boolean {
  const value = raw.replace(/\s+#.*$/, '').trim();
  if (value.startsWith('"') && value.endsWith('"')) return value.slice(1, -1);
  if (value === 'true' || value === 'false') return value === 'true';
  const number = Number(value);
  return Number.isFinite(number) ? number : value;
}

const repositoryRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../../..');

export function loadTradeBackendConfig(configPath = process.env.LUMIN_CONFIG_FILE ?? path.resolve(repositoryRoot, 'config/trade_backend.toml')): TradeBackendConfig {
  const values: Record<string, string | number | boolean> = {};
  const resolvedPath = path.isAbsolute(configPath) ? configPath : path.resolve(repositoryRoot, configPath);
  for (const line of readFileSync(resolvedPath, 'utf8').split(/\r?\n/)) {
    const match = line.match(/^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+?)\s*$/);
    if (match) values[match[1]] = parseValue(match[2]);
  }
  const tlsPath = (key: string): string => {
    const value = String(values[key] ?? '');
    return value && !path.isAbsolute(value) ? path.resolve(repositoryRoot, value) : value;
  };
  return {
    host: String(values.host ?? '0.0.0.0'),
    port: Number(values.port ?? 19990),
    serve_frontend: Boolean(values.serve_frontend ?? false),
    frontend_dist_dir: String(values.frontend_dist_dir ?? 'modules/portal/frontend/trade-web/dist'),
    api_mode: String(values.api_mode ?? 'real'),
    env_file: String(values.env_file ?? 'config/env.toml'),
    storage_mode: String(values.storage_mode ?? 'memory').toLowerCase(),
    require_real_data: Boolean(values.require_real_data ?? false),
    market_replay: Boolean(values.market_replay ?? false),
    kline_service_url: String(values.kline_service_url ?? ''),
    market_replay_interval_ms: Number(values.market_replay_interval_ms ?? 3000),
    trade_manager_grpc_addr: String(values.trade_manager_grpc_addr ?? ''),
    trade_manager_grpc_token: String(process.env.TRADE_MANAGER_GRPC_TOKEN ?? values.trade_manager_grpc_token ?? ''),
    trade_manager_grpc_tls_ca_file: tlsPath('trade_manager_grpc_tls_ca_file'),
    trade_manager_grpc_tls_cert_file: tlsPath('trade_manager_grpc_tls_cert_file'),
    trade_manager_grpc_tls_key_file: tlsPath('trade_manager_grpc_tls_key_file'),
    query_gateway_grpc_addr: String(values.query_gateway_grpc_addr ?? ''),
    query_gateway_grpc_token: String(process.env.QUERY_GATEWAY_GRPC_TOKEN ?? values.query_gateway_grpc_token ?? ''),
    query_gateway_grpc_tls_ca_file: tlsPath('query_gateway_grpc_tls_ca_file'),
    query_gateway_grpc_tls_cert_file: tlsPath('query_gateway_grpc_tls_cert_file'),
    query_gateway_grpc_tls_key_file: tlsPath('query_gateway_grpc_tls_key_file'),
  };
}
