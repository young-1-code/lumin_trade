import Fastify, { type FastifyInstance } from 'fastify';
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

export interface AppOptions {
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
  accountQuery?: TradeAccountQueryClient;
  /** Only enabled by embedded tests/local demos; production must use trade-manager. */
  allowLocalQuery?: boolean;
  envFile?: string;
  /** 测试或嵌入场景注入带账户授权范围的认证服务。 */
  auth?: AuthService;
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

  registerRoutes(app, {
    ledger,
    auth,
    idempotency,
    tradeManager,
    tradeQuery,
    accountQuery,
    localQuery,
    allowLocalMutations: !useDatabase && !options.requireRealData,
  });
  await registerPush(app, {
    ledger,
    auth,
    push,
    liveQuotes: options.liveQuotes,
    quoteIntervalMs: positiveInterval(
      options.marketReplayIntervalMs,
      3_000,
    ),
    onAudit: (actor, action, target, detail, acctId) => ledger.audit(actor, action, target, detail, acctId),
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
  return app;
}

async function main(): Promise<void> {
  const config = loadTradeBackendConfig();
  const app = await buildApp({
    marketReplay: config.market_replay,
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
