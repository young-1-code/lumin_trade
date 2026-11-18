import Fastify, { type FastifyInstance } from 'fastify';
import { AuthService } from './auth/authService.js';
import { Ledger } from './domain/ledger.js';
import { IdempotencyStore } from './http/idempotency.js';
import { registerRoutes } from './http/routes.js';
import { PushGateway } from './push/gateway.js';
import { registerPush } from './push/server.js';
import { MarketReplay } from './replay/marketReplay.js';
import { MARKET_REPLAY_DATA } from './replay/marketReplayData.js';
import { TradeGatewayGrpcClient, type TradeGatewayClient } from './gateway/tradeGatewayGrpc.js';
import { TradeGatewayReportStream, type GatewayReportSource } from './gateway/tradeGatewayReports.js';
import { loadTradeBackendConfig } from './config.js';

export interface AppOptions {
  /** 测试时关掉行情定时推送，避免用例之间互相污染。 */
  liveQuotes?: boolean;
  /** 使用抓取的公开日线样本循环回放；服务启动时来自 config/trade_backend.toml。 */
  marketReplay?: boolean;
  /** 覆盖行情推送间隔，单位毫秒。 */
  marketReplayIntervalMs?: number;
  /** 测试或嵌入场景注入写路径客户端；服务启动时来自配置文件。 */
  tradeGateway?: TradeGatewayClient;
  /** 查询网关的异步回报流；服务启动时来自配置文件。 */
  gatewayReports?: GatewayReportSource;
  tradeGatewayAddress?: string;
  gatewayReportsAddress?: string;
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
  const replayEnabled = options.marketReplay ?? false;
  const replay = replayEnabled ? new MarketReplay(MARKET_REPLAY_DATA) : undefined;
  const ledger = new Ledger((event) => {
    push.publish(event);
  }, { replay });
  const auth = options.auth ?? new AuthService();
  const idempotency = new IdempotencyStore();
  const tradeGateway = options.tradeGateway ?? (
    options.tradeGatewayAddress
      ? new TradeGatewayGrpcClient(options.tradeGatewayAddress)
      : undefined
  );
  const gatewayReports = options.gatewayReports ?? (
    options.gatewayReportsAddress
      ? new TradeGatewayReportStream(options.gatewayReportsAddress)
      : undefined
  );
  gatewayReports?.start((report) => {
    // Ledger owns the event-kind dispatch so embedded and streaming callers
    // share the same de-duplication and WS publication path.
    ledger.ingestGatewayReport(report);
  });

  registerRoutes(app, { ledger, auth, idempotency, gateway: tradeGateway });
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
  return app;
}

async function main(): Promise<void> {
  const config = loadTradeBackendConfig();
  const app = await buildApp({
    marketReplay: config.market_replay,
    marketReplayIntervalMs: config.market_replay_interval_ms,
    tradeGatewayAddress: config.trade_gateway_grpc_addr || undefined,
    gatewayReportsAddress: config.query_gateway_grpc_addr || undefined,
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
