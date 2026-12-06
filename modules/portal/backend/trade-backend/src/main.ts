import { KlineClient, type KlineSource } from './gateway/klineClient.js';
import Fastify, { type FastifyInstance } from 'fastify';
import fs from 'node:fs';
import { promises as fsPromises } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { AuthService } from './auth/authService.js';
import { Ledger } from './domain/ledger.js';
import { IdempotencyStore } from './http/idempotency.js';
import { registerRoutes } from './http/routes.js';
import { PushGateway } from './push/gateway.js';
import { registerPush } from './push/server.js';
import { MarketReplay } from './replay/marketReplay.js';
import { MARKET_REPLAY_DATA } from './replay/marketReplayData.js';
import { TradeManagerGrpcClient, type TradeManagerClient } from './gateway/tradeManagerGrpc.js';
import { TradeGatewayReportStream, type GatewayReportSource } from './gateway/tradeGatewayReports.js';
import { TradeHistoryGrpcClient, type TradeHistorySource } from './gateway/tradeHistoryGrpc.js';
import { loadTradeBackendConfig } from './config.js';
import { createTradeMysqlRepository, loadMysqlConfig } from './storage/tradeMysqlRepository.js';
import type { AuthUser } from './auth/authService.js';
import { CODES } from './domain/seed.js';
import type { GrpcTlsOptions } from './gateway/grpcTransport.js';
import { LedgerQueryClient, TradeHistoryQueryClient, type TradeQueryClient } from './gateway/tradeQuery.js';
import { LedgerAccountQueryClient, TradeManagerAccountQueryClient, type TradeAccountQueryClient } from './gateway/tradeAccountQuery.js';
import { LedgerOperationalQueryClient, TradeManagerOperationalQueryClient, type TradeOperationalQueryClient } from './gateway/tradeOperationalQuery.js';

export interface AppOptions {
  klineServiceUrl?: string;
  kline?: KlineSource;
  /** 测试时关掉行情定时推送，避免用例之间互相污染。 */
  liveQuotes?: boolean;
  /** Seed the in-memory projection for local demo/test runs. */
  seedData?: boolean;
  /** 使用抓取的公开日线样本循环回放；服务启动时来自 config/trade_backend.toml。 */
  marketReplay?: boolean;
  /** 覆盖行情推送间隔，单位毫秒。 */
  marketReplayIntervalMs?: number;
  /** 测试或嵌入场景注入写路径客户端；服务启动时来自配置文件。 */
  tradeManager?: TradeManagerClient;
  /** 查询网关的异步回报流；服务启动时来自配置文件。 */
  gatewayReports?: GatewayReportSource;
  /** Preferred northbound trade-manager command endpoint. */
  tradeManagerAddress?: string;
  tradeManagerToken?: string;
  tradeManagerTls?: GrpcTlsOptions;
  gatewayReportsAddress?: string;
  gatewayReportsToken?: string;
  gatewayReportsTls?: GrpcTlsOptions;
  tradeHistory?: TradeHistorySource;
  hydrateTradeHistory?: boolean;
  /** `mysql`/`database` loads admin accounts and users from config/env.toml. */
  storageMode?: 'memory' | 'mysql' | 'database';
  /** Reject local write fallbacks when no trade-manager/gateway is configured. */
  requireRealData?: boolean;
  tradeQuery?: TradeQueryClient;
  operationalQuery?: TradeOperationalQueryClient;
  accountQuery?: TradeAccountQueryClient;
  /** Only enabled by embedded tests/local demos; production must use trade-manager. */
  allowLocalQuery?: boolean;
  envFile?: string;
  /** 测试或嵌入场景注入带账户授权范围的认证服务。 */
  auth?: AuthService;
  /** Serve the built trade-web SPA from this Fastify instance. */
  serveFrontend?: boolean;
  /** Absolute path to trade-web's Vite build output. */
  frontendDist?: string;
}

const DEFAULT_FRONTEND_DIST = path.resolve(
  path.dirname(fileURLToPath(import.meta.url)),
  '../../../frontend/trade-web/dist',
);

const CONTENT_TYPES: Record<string, string> = {
  '.css': 'text/css; charset=utf-8',
  '.gif': 'image/gif',
  '.html': 'text/html; charset=utf-8',
  '.ico': 'image/x-icon',
  '.jpeg': 'image/jpeg',
  '.jpg': 'image/jpeg',
  '.js': 'text/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.map': 'application/json; charset=utf-8',
  '.png': 'image/png',
  '.svg': 'image/svg+xml',
  '.webp': 'image/webp',
  '.woff': 'font/woff',
  '.woff2': 'font/woff2',
};

function isInside(root: string, candidate: string): boolean {
  const relative = path.relative(root, candidate);
  return relative === '' || (relative !== '..' && !relative.startsWith(`..${path.sep}`) && !path.isAbsolute(relative));
}

async function registerFrontend(app: FastifyInstance, frontendDist: string): Promise<void> {
  const root = path.resolve(frontendDist);
  const indexPath = path.join(root, 'index.html');
  try {
    await fsPromises.access(indexPath, fs.constants.R_OK);
  } catch {
    throw new Error(`trade-web dist 目录不存在或不可读: ${root}`);
  }

  // Fastify's not-found handler runs after the API and WebSocket routes. This
  // keeps /api and /ws authoritative while allowing BrowserRouter paths such as
  // /order and /algo to fall back to the SPA entry document.
  app.setNotFoundHandler(async (request, reply) => {
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      return reply.code(404).send({ code: 40401, message: '接口不存在', data: null });
    }

    const requestPath = request.url.split('?', 1)[0];
    if (requestPath.startsWith('/api/') || requestPath === '/ws') {
      return reply.code(404).send({ code: 40401, message: '接口不存在', data: null });
    }

    let decodedPath: string;
    try {
      decodedPath = decodeURIComponent(requestPath);
    } catch {
      return reply.code(400).send({ code: 40001, message: '资源路径无效', data: null });
    }

    const relativePath = decodedPath.replace(/^\/+/, '');
    const requestedFile = path.resolve(root, relativePath);
    if (!isInside(root, requestedFile)) {
      return reply.code(400).send({ code: 40001, message: '资源路径无效', data: null });
    }

    let filePath: string | null = null;
    try {
      const stat = await fsPromises.stat(requestedFile);
      if (stat.isFile()) {
        filePath = requestedFile;
      }
    } catch {
      // A missing path may still be a React Router route. It falls back to the
      // SPA entry below unless it looks like a static asset request.
    }

    if (filePath === null && (decodedPath.startsWith('/assets/') || path.extname(decodedPath) !== '')) {
      return reply.code(404).send({ code: 40401, message: '静态资源不存在', data: null });
    }
    filePath ??= indexPath;

    const extension = path.extname(filePath).toLowerCase();
    reply.type(CONTENT_TYPES[extension] ?? 'application/octet-stream');
    reply.header(
      'cache-control',
      filePath === indexPath ? 'no-cache' : 'public, max-age=31536000, immutable',
    );
    if (request.method === 'HEAD') {
      return reply.send();
    }
    return reply.send(fs.createReadStream(filePath));
  });
}

function positiveInterval(value: number | undefined, fallback: number): number {
  return value && Number.isFinite(value) && value > 0 ? Math.floor(value) : fallback;
}

export async function buildApp(options: AppOptions = {}): Promise<FastifyInstance> {
  const app = Fastify({ logger: false });
  const localWebOrigins = new Set([
    'http://localhost:9990',
    'http://127.0.0.1:9990',
  ]);

  // trade-web 与 BFF 本地开发时分别运行在 9990/19990，需要允许跨端口请求。
  // 仅允许本地交易终端来源。
  app.addHook('onRequest', async (request, reply) => {
    const origin = request.headers.origin;
    if (origin && localWebOrigins.has(origin)) {
      reply.header('Access-Control-Allow-Origin', origin);
      reply.header('Access-Control-Allow-Credentials', 'true');
      reply.header('Vary', 'Origin');
      reply.header('Access-Control-Allow-Headers', 'Content-Type, Authorization, Idempotency-Key');
      reply.header('Access-Control-Allow-Methods', 'GET, POST, PUT, PATCH, DELETE, OPTIONS');
    }
    if (request.method === 'OPTIONS') {
      return reply.status(204).send();
    }
  });
  const push = new PushGateway();
  const storageMode = options.storageMode ?? 'memory';
  const useDatabase = storageMode === 'mysql' || storageMode === 'database';
  let storage: Awaited<ReturnType<typeof createTradeMysqlRepository>> | undefined;
  let storedUsers: AuthUser[] | undefined;
  let storedAccounts;
  let storedCodes;
  if (useDatabase) {
    storage = await createTradeMysqlRepository(loadMysqlConfig(options.envFile));
    await storage.ping();
    const snapshot = await storage.snapshot();
    storedUsers = snapshot.users;
    storedAccounts = snapshot.accounts;
    // An optional instrument table is authoritative when present. With no
    // such table, keep only the checked-in reference catalog for validation;
    // order/position/fund facts still never come from it.
    storedCodes = snapshot.codes.length > 0 ? snapshot.codes : CODES;
  }
  const replayEnabled = options.marketReplay ?? false;
  const replay = replayEnabled ? new MarketReplay(MARKET_REPLAY_DATA) : undefined;
  const ledger = new Ledger((event) => {
    push.publish(event);
  }, {
    replay,
    seedData: useDatabase ? false : options.seedData,
    accounts: storedAccounts,
    codes: storedCodes,
    allowSyntheticQuotes: !useDatabase,
  });
  const auth = options.auth ?? new AuthService(storedUsers);
  const idempotency = new IdempotencyStore();
  const tradeManager = options.tradeManager ?? (
    options.tradeManagerAddress ? new TradeManagerGrpcClient(options.tradeManagerAddress, options.tradeManagerToken, options.tradeManagerTls) : undefined
  );
  const gatewayReports = options.gatewayReports ?? (
    options.gatewayReportsAddress
      ? new TradeGatewayReportStream(options.gatewayReportsAddress, 500, options.gatewayReportsToken, options.gatewayReportsTls)
      : undefined
  );
  const tradeHistory = options.tradeHistory ?? (
    options.tradeManagerAddress
      ? new TradeHistoryGrpcClient(options.tradeManagerAddress, options.tradeManagerToken, options.tradeManagerTls)
      : undefined
  );
  const allowLocalQuery = options.allowLocalQuery ?? storageMode === 'memory';
  const tradeQuery = options.tradeQuery
    ?? (tradeHistory ? new TradeHistoryQueryClient(tradeHistory) : undefined)
    ?? (allowLocalQuery ? new LedgerQueryClient(ledger) : undefined);
  const localQuery = tradeQuery instanceof LedgerQueryClient;
  const accountQuery = options.accountQuery
    ?? (options.tradeManagerAddress
      ? new TradeManagerAccountQueryClient(options.tradeManagerAddress, options.tradeManagerToken, options.tradeManagerTls)
      : undefined)
    ?? (allowLocalQuery ? new LedgerAccountQueryClient(ledger) : undefined);
  const operationalQuery = options.operationalQuery
    ?? (options.tradeManagerAddress
      ? new TradeManagerOperationalQueryClient(options.tradeManagerAddress, options.tradeManagerToken, options.tradeManagerTls)
      : undefined)
    ?? (allowLocalQuery ? new LedgerOperationalQueryClient(ledger) : undefined);
  // Durable query mode must not rebuild a second business ledger in BFF
  // memory. Hydration remains available only for explicitly enabled embedded
  // tests/local projections.
  const shouldHydrateTradeHistory = options.hydrateTradeHistory ?? Boolean(allowLocalQuery && useDatabase && tradeHistory);
  if (tradeHistory && shouldHydrateTradeHistory) {
    try {
      const snapshot = await tradeHistory.snapshot(ledger.accounts().map((account) => account.acctId));
      ledger.hydrateHistory(snapshot);
    } catch (error) {
      app.log.warn({ err: error }, 'trade-manager history bootstrap failed; continuing with live projections');
    }
  }
  gatewayReports?.start((report) => {
    // Ledger owns the event-kind dispatch so embedded and streaming callers
    // share the same de-duplication and WS publication path.
    ledger.ingestGatewayReport(report);
  });

  const kline = options.kline ?? (options.klineServiceUrl ? new KlineClient(options.klineServiceUrl) : undefined);
  const dependencyState = () => ({
    storage: useDatabase ? 'connected' : 'memory',
    tradeManager: tradeManager ? 'configured' : 'missing',
    tradeQuery: tradeQuery ? 'configured' : 'missing',
    accountQuery: accountQuery ? 'configured' : 'missing',
    operationalQuery: operationalQuery ? 'configured' : 'missing',
    kline: kline ? 'configured' : 'missing',
  });
  const productionDependenciesConfigured = !options.requireRealData || Boolean(
    tradeManager && tradeQuery && accountQuery && operationalQuery && kline,
  );
  const dependencyReadiness = async () => {
    const dependencies = dependencyState();
    // K-line is optional in the local memory/demo adapter. Once configured,
    // however, it must answer its own readiness probe before the BFF reports
    // ready; production always requires it through requireRealData.
    let klineReady = !kline && !options.requireRealData;
    if (kline) klineReady = true;
    if (kline?.ready) klineReady = await kline.ready();
    const ready = productionDependenciesConfigured && klineReady;
    return {
      ready,
      dependencies: { ...dependencies, kline: klineReady ? 'ready' : dependencies.kline },
    };
  };
  app.get('/healthz', async (_request, reply) => reply.code(200).send({ status: 'ok' }));
  app.get('/readyz', async (_request, reply) => {
    const { ready, dependencies } = await dependencyReadiness();
    return reply.code(ready ? 200 : 503).send({
      status: ready ? 'ready' : 'not_ready',
      dependencies,
    });
  });
  app.get('/metrics', async (_request, reply) => {
    const { ready, dependencies } = await dependencyReadiness();
    const labels = Object.entries(dependencies).map(([name, state]) =>
      `lumin_trade_backend_dependency_ready{dependency="${name}"} ${state === 'configured' || state === 'connected' || state === 'ready' ? 1 : 0}`,
    );
    return reply.type('text/plain; version=0.0.4').send([
      '# HELP lumin_trade_backend_ready Whether production dependencies are configured.',
      '# TYPE lumin_trade_backend_ready gauge',
      `lumin_trade_backend_ready ${ready ? 1 : 0}`,
      '# HELP lumin_trade_backend_dependency_ready Whether a named dependency is configured.',
      '# TYPE lumin_trade_backend_dependency_ready gauge',
      ...labels,
    ].join('\n') + '\n');
  });
  registerRoutes(app, {
    kline,
    ledger,
    auth,
    idempotency,
    tradeManager,
    tradeQuery,
    accountQuery,
    operationalQuery,
    localQuery,
    allowLocalMutations: !useDatabase && !options.requireRealData,
  });
  await registerPush(app, {
    kline,
    ledger,
    auth,
    push,
    liveQuotes: options.liveQuotes,
    quoteIntervalMs: positiveInterval(
      options.marketReplayIntervalMs,
      3_000,
    ),
    // Audit records are facts owned by the operational query service in
    // durable mode. Keep the local callback only for the explicit memory
    // adapter used by tests and offline demos.
    onAudit: localQuery ? (actor, action, target, detail, acctId) => ledger.audit(actor, action, target, detail, acctId) : undefined,
  });
  if (gatewayReports) {
    app.addHook('onClose', async () => {
      gatewayReports.stop();
    });
  }
  if (storage) {
    app.addHook('onClose', async () => {
      await storage?.close();
    });
  }
  if (options.serveFrontend) {
    await registerFrontend(app, options.frontendDist ?? DEFAULT_FRONTEND_DIST);
  }
  return app;
}

async function main(): Promise<void> {
  const config = loadTradeBackendConfig();
  const app = await buildApp({
    marketReplay: config.market_replay,
    klineServiceUrl: config.kline_service_url || undefined,
    marketReplayIntervalMs: config.market_replay_interval_ms,
    tradeManagerAddress: config.trade_manager_grpc_addr || undefined,
    tradeManagerToken: config.trade_manager_grpc_token || undefined,
    tradeManagerTls: {
      caFile: config.trade_manager_grpc_tls_ca_file || undefined,
      certFile: config.trade_manager_grpc_tls_cert_file || undefined,
      keyFile: config.trade_manager_grpc_tls_key_file || undefined,
    },
    gatewayReportsAddress: config.query_gateway_grpc_addr || undefined,
    gatewayReportsToken: config.query_gateway_grpc_token || undefined,
    gatewayReportsTls: {
      caFile: config.query_gateway_grpc_tls_ca_file || undefined,
      certFile: config.query_gateway_grpc_tls_cert_file || undefined,
      keyFile: config.query_gateway_grpc_tls_key_file || undefined,
    },
    storageMode: config.storage_mode as 'memory' | 'mysql' | 'database',
    requireRealData: config.require_real_data,
    envFile: config.env_file,
    serveFrontend: config.serve_frontend,
    frontendDist: path.resolve(
      path.dirname(fileURLToPath(import.meta.url)),
      '../../../../..',
      config.frontend_dist_dir,
    ),
    // In production there is no quote replay fallback. A replay can still be
    // explicitly enabled for a local experiment by setting market_replay=true.
    liveQuotes: config.market_replay,
  });
  const port = config.port;
  const host = config.host;
  await app.listen({ port, host });
  app.log.info(`trade-backend listening on ${host}:${port}`);
}

const invokedDirectly = process.argv[1] && import.meta.url.endsWith(process.argv[1].replace(/\\/g, '/'));
if (invokedDirectly) {
  main().catch((error: unknown) => {
    console.error(error);
    process.exit(1);
  });
}
