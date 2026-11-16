import type { FastifyInstance, FastifyReply, FastifyRequest } from 'fastify';
import { bearerToken, type AuthService } from '../auth/authService.js';
import type { Ledger } from '../domain/ledger.js';
import { ApiError, type ParentAction, type ParentStatus, type PlaceOrderRequest, type T0Action } from '../domain/types.js';
import type { IdempotencyStore } from './idempotency.js';
import type { TradeGatewayClient } from '../gateway/tradeGatewayGrpc.js';

interface Deps {
  ledger: Ledger;
  auth: AuthService;
  idempotency: IdempotencyStore;
  gateway?: TradeGatewayClient;
}

function sendError(reply: FastifyReply, caught: unknown): void {
  if (caught instanceof ApiError) {
    void reply.status(caught.status).send({ code: caught.code, message: caught.message, data: null });
    return;
  }
  const message = caught instanceof Error ? caught.message : '系统异常';
  void reply.status(500).send({ code: 50000, message, data: null });
}

function ok(reply: FastifyReply, data: unknown, status = 200): void {
  void reply.status(status).send({ code: 0, message: 'ok', data });
}

/** 变更类请求：同一个 Idempotency-Key 直接回放第一次的结果。 */
function replay(idempotency: IdempotencyStore, request: FastifyRequest, reply: FastifyReply): boolean {
  const key = request.headers['idempotency-key'];
  const cached = idempotency.get(typeof key === 'string' ? key : undefined);
  if (cached === null) {
    return false;
  }
  void reply.status(200).send(cached);
  return true;
}

function remember(idempotency: IdempotencyStore, request: FastifyRequest, data: unknown): unknown {
  const key = request.headers['idempotency-key'];
  const body = { code: 0, message: 'ok', data };
  idempotency.put(typeof key === 'string' ? key : undefined, body);
  return body;
}

export function registerRoutes(app: FastifyInstance, deps: Deps): void {
  const { ledger, auth, idempotency } = deps;

  app.setErrorHandler((error, _request, reply) => {
    sendError(reply, error);
  });

  const guard = (request: FastifyRequest) =>
    auth.require(bearerToken(request.headers.authorization));

  app.post('/api/v1/auth/login', (request, reply) => {
    try {
      ok(reply, auth.login(request.body as { username?: string; password?: string; totp?: string }));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/auth/logout', (request, reply) => {
    auth.logout(bearerToken(request.headers.authorization));
    ok(reply, null);
  });

  app.post('/api/v1/auth/ws-token', (request, reply) => {
    try {
      guard(request);
      const token = bearerToken(request.headers.authorization) as string;
      ok(reply, { wsToken: auth.refreshWsToken(token) });
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/auth/profile', (request, reply) => {
    try {
      const session = guard(request);
      ok(reply, { user: session, accounts: session.accounts });
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/boot', (request, reply) => {
    try {
      guard(request);
      ok(reply, ledger.boot());
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/quotes/:code', (request, reply) => {
    try {
      guard(request);
      const { code } = request.params as { code: string };
      ok(reply, ledger.quote(code));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/orders', async (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const input = request.body as PlaceOrderRequest;
      const keyHeader = request.headers['idempotency-key'];
      const gatewayKey = typeof keyHeader === 'string' && keyHeader.length > 0
        ? keyHeader
        : `http-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      const order = deps.gateway
        ? ledger.ingestGatewayOrder(await deps.gateway.placeOrder(input, gatewayKey, session.name), session.name)
        : ledger.placeOrder(input, session.name);
      void reply.status(200).send(remember(idempotency, request, order));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.delete('/api/v1/orders/:orderId', async (request, reply) => {
    try {
      const session = guard(request);
      const { orderId } = request.params as { orderId: string };
      if (deps.gateway) {
        const keyHeader = request.headers['idempotency-key'];
        const gatewayKey = typeof keyHeader === 'string' && keyHeader.length > 0
          ? keyHeader
          : `cancel-${Date.now()}-${Math.random().toString(36).slice(2)}`;
        await deps.gateway.cancelOrder(orderId, gatewayKey, session.name);
      }
      ledger.cancelOrder(orderId, session.name);
      ok(reply, null);
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/orders/cancel-batch', (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const result = ledger.cancelBatch(request.body as never, session.name);
      void reply.status(200).send(remember(idempotency, request, result));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/orders', (request, reply) => {
    try {
      guard(request);
      const query = request.query as { acctId?: string; status?: string };
      ok(reply, ledger.listOrders(query));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/fills', (request, reply) => {
    try {
      const session = guard(request);
      const query = request.query as { acctId?: string; date?: string };
      // 前端成交页只按日期查询，账户由当前会话决定，避免串到别的账户。
      const acctId = query.acctId ?? session.accounts[0]?.acctId;
      ok(reply, ledger.listFills({ ...query, acctId }));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/positions', (request, reply) => {
    try {
      guard(request);
      const { acct } = request.query as { acct?: string };
      if (!acct) {
        throw new ApiError(10001, '缺少账户参数');
      }
      ok(reply, ledger.positions(acct));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/parent-orders', (request, reply) => {
    try {
      guard(request);
      const { status } = request.query as { status?: ParentStatus };
      ok(reply, ledger.listParents(status));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/parent-orders/:parentId', (request, reply) => {
    try {
      guard(request);
      const { parentId } = request.params as { parentId: string };
      ok(reply, ledger.getParent(parentId));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/parent-orders', (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const parent = ledger.createParent(request.body as never, session.name);
      void reply.status(200).send(remember(idempotency, request, parent));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/parent-orders/:parentId/actions', (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const { parentId } = request.params as { parentId: string };
      const body = request.body as { action: ParentAction } & Record<string, unknown>;
      const parent = ledger.parentAction(parentId, body.action, body, session.name);
      void reply.status(200).send(remember(idempotency, request, parent));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/t0-instances', (request, reply) => {
    try {
      guard(request);
      ok(reply, ledger.listInstances());
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/t0-instances/:instanceId', (request, reply) => {
    try {
      guard(request);
      const { instanceId } = request.params as { instanceId: string };
      ok(reply, ledger.getInstance(instanceId));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/t0-instances', (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const instance = ledger.createInstance(request.body as never, session.name);
      void reply.status(200).send(remember(idempotency, request, instance));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/t0-instances/:instanceId/actions', (request, reply) => {
    try {
      const session = guard(request);
      if (replay(idempotency, request, reply)) {
        return;
      }
      const { instanceId } = request.params as { instanceId: string };
      const { action } = request.body as { action: T0Action };
      const instance = ledger.instanceAction(instanceId, action, session.name);
      void reply.status(200).send(remember(idempotency, request, instance));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/risk-alerts', (request, reply) => {
    try {
      guard(request);
      ok(reply, ledger.listAlerts());
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/audit-logs', (request, reply) => {
    try {
      guard(request);
      ok(reply, ledger.listAudits());
    } catch (caught) {
      sendError(reply, caught);
    }
  });
}
