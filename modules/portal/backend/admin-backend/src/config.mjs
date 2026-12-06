import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const repositoryRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../../..');

function valueOf(raw) {
  const value = raw.replace(/\s+#.*$/, '').trim();
  if (value.startsWith('"') && value.endsWith('"')) return value.slice(1, -1);
  if (value === 'true' || value === 'false') return value === 'true';
  const number = Number(value);
  return Number.isFinite(number) ? number : value;
}

function serviceToken(raw, storageMode) {
  const configured = String(raw ?? '').trim();
  if (configured) return configured;
  // Keep the documented fixture only for the in-memory development backend.
  // Durable deployments must provide a token through config or the environment.
  return storageMode === 'memory' ? 'ops-agent-local-dev' : '';
}

export function loadAdminBackendConfig(configPath = process.env.LUMIN_CONFIG_FILE) {
  const candidates = [
    configPath && (path.isAbsolute(configPath) ? configPath : path.resolve(repositoryRoot, configPath)),
    path.resolve(process.cwd(), 'config/admin_backend.toml'),
    path.resolve(repositoryRoot, 'config/admin_backend.toml'),
  ].filter(Boolean);
  const pathToRead = candidates.find((candidate) => fs.existsSync(candidate));
  if (!pathToRead) {
    const storageMode = String(process.env.ADMIN_BACKEND_STORAGE ?? 'memory').toLowerCase();
    return {
      host: String(process.env.HOST ?? '127.0.0.1'),
      port: Number(process.env.PORT ?? 19991),
      serveFrontend: String(process.env.ADMIN_SERVE_FRONTEND ?? 'false').toLowerCase() === 'true',
      frontendDistDir: String(process.env.ADMIN_FRONTEND_DIST_DIR ?? 'modules/portal/frontend/admin-web/dist'),
      role: String(process.env.ADMIN_BACKEND_ROLE ?? 'all'),
      opsAgentUrl: String(process.env.OPS_AGENT_URL ?? 'http://127.0.0.1:19992'),
      opsAgentServiceToken: serviceToken(process.env.OPS_AGENT_SERVICE_TOKEN, storageMode),
      opsAgentTimeoutMs: Number(process.env.OPS_AGENT_TIMEOUT_MS ?? 10000),
      opsAgentStaleMs: Number(process.env.OPS_AGENT_STALE_MS ?? 60000),
      envFile: String(process.env.LUMIN_ENV_FILE ?? path.resolve(repositoryRoot, 'config/env.toml')),
      storageMode,
      autoMigrate: process.env.ADMIN_BACKEND_AUTO_MIGRATE === undefined ? true : process.env.ADMIN_BACKEND_AUTO_MIGRATE !== '0',
      controlPlaneIntervalMs: Number(process.env.CONTROL_PLANE_INTERVAL_MS ?? 5000),
      outboxDispatchUrl: String(process.env.ADMIN_OUTBOX_DISPATCH_URL ?? ''),
      outboxDispatchToken: String(process.env.ADMIN_OUTBOX_DISPATCH_TOKEN ?? ''),
      outboxIntervalMs: Number(process.env.ADMIN_OUTBOX_INTERVAL_MS ?? 1000),
    };
  }
  const values = {};
  for (const line of fs.readFileSync(pathToRead, 'utf8').split(/\r?\n/)) {
    const match = line.match(/^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+?)\s*$/);
    if (match) values[match[1]] = valueOf(match[2]);
  }
  const storageMode = String(process.env.ADMIN_BACKEND_STORAGE ?? values.storage_mode ?? 'memory').toLowerCase();
  return {
    host: String(process.env.HOST ?? values.host ?? '127.0.0.1'),
    port: Number(process.env.PORT ?? values.port ?? 19991),
    serveFrontend: process.env.ADMIN_SERVE_FRONTEND === undefined
      ? Boolean(values.serve_frontend ?? false)
      : process.env.ADMIN_SERVE_FRONTEND === '1' || process.env.ADMIN_SERVE_FRONTEND.toLowerCase() === 'true',
    frontendDistDir: String(process.env.ADMIN_FRONTEND_DIST_DIR ?? values.frontend_dist_dir ?? 'modules/portal/frontend/admin-web/dist'),
    role: String(process.env.ADMIN_BACKEND_ROLE ?? values.role ?? 'all'),
    opsAgentUrl: String(process.env.OPS_AGENT_URL ?? values.ops_agent_url ?? 'http://127.0.0.1:19992'),
    opsAgentServiceToken: serviceToken(process.env.OPS_AGENT_SERVICE_TOKEN ?? values.ops_agent_service_token, storageMode),
    opsAgentTimeoutMs: Number(process.env.OPS_AGENT_TIMEOUT_MS ?? values.ops_agent_timeout_ms ?? 10000),
    opsAgentStaleMs: Number(process.env.OPS_AGENT_STALE_MS ?? values.ops_agent_stale_ms ?? 60000),
    envFile: String(process.env.LUMIN_ENV_FILE ?? values.env_file ?? path.resolve(repositoryRoot, 'config/env.toml')),
    storageMode,
    autoMigrate: process.env.ADMIN_BACKEND_AUTO_MIGRATE === undefined ? Boolean(values.auto_migrate ?? true) : process.env.ADMIN_BACKEND_AUTO_MIGRATE !== '0',
    controlPlaneIntervalMs: Number(process.env.CONTROL_PLANE_INTERVAL_MS ?? values.control_plane_interval_ms ?? 5000),
    outboxDispatchUrl: String(process.env.ADMIN_OUTBOX_DISPATCH_URL ?? values.outbox_dispatch_url ?? ''),
    outboxDispatchToken: String(process.env.ADMIN_OUTBOX_DISPATCH_TOKEN ?? values.outbox_dispatch_token ?? ''),
    outboxIntervalMs: Number(process.env.ADMIN_OUTBOX_INTERVAL_MS ?? values.outbox_interval_ms ?? 1000),
  };
}
