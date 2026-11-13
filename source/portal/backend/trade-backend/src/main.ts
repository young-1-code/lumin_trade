import Fastify, { type FastifyInstance } from 'fastify';
import { AuthService } from './auth/authService.js';
import { Ledger } from './domain/ledger.js';
import { IdempotencyStore } from './http/idempotency.js';
import { registerRoutes } from './http/routes.js';
import { PushGateway } from './push/gateway.js';
import { registerPush } from './push/server.js';

export interface AppOptions {
  /** 测试时关掉行情定时推送，避免用例之间互相污染。 */
  liveQuotes?: boolean;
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
  const ledger = new Ledger((event) => {
    push.publish(event);
  });
  const auth = new AuthService();
  const idempotency = new IdempotencyStore();

  registerRoutes(app, { ledger, auth, idempotency });
  await registerPush(app, {
    ledger,
    auth,
    push,
    liveQuotes: options.liveQuotes,
    onAudit: (actor, action, target, detail) => ledger.audit(actor, action, target, detail),
  });
  return app;
}

async function main(): Promise<void> {
  const app = await buildApp();
  const port = Number(process.env.PORT ?? 19990);
  const host = process.env.HOST ?? '0.0.0.0';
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
