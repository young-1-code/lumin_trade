import type { KlineSource } from '../gateway/klineClient.js';
import type { FastifyInstance, FastifyReply, FastifyRequest } from 'fastify';
import { bearerToken, type AuthService } from '../auth/authService.js';
import type { Ledger } from '../domain/ledger.js';
import { canTransition, canTransitionT0 } from '../domain/stateMachine.js';
import {
  ApiError,
  type CancelBatchFilter,
  type ParentAction,
  type ParentOrder,
  type ParentStatus,
  type PlaceOrderRequest,
  type CreateT0Request,
  type T0Action,
} from '../domain/types.js';
import type { IdempotencyStore } from './idempotency.js';
import type { TradeManagerClient } from '../gateway/tradeManagerGrpc.js';
import type { TradeQueryClient } from '../gateway/tradeQuery.js';
import type { TradeAccountQueryClient } from '../gateway/tradeAccountQuery.js';
import type { TradeOperationalQueryClient } from '../gateway/tradeOperationalQuery.js';

interface Deps {
  kline?: KlineSource;
  ledger: Ledger;
  auth: AuthService;
  idempotency: IdempotencyStore;
  tradeManager?: TradeManagerClient;
  tradeQuery?: TradeQueryClient;
  accountQuery?: TradeAccountQueryClient;
  operationalQuery?: TradeOperationalQueryClient;
  /** True only for the explicit memory-mode test/demo adapter. */
  localQuery?: boolean;
  /** Production must never mutate the process-local projection as a fallback. */
  allowLocalMutations?: boolean;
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
function scopedKey(request: FastifyRequest, scope: string): string | undefined {
  const key = request.headers['idempotency-key'];
  return typeof key === 'string' && key.length > 0 ? `${scope}:${key}` : undefined;
}

function replay(
  idempotency: IdempotencyStore,
  request: FastifyRequest,
  reply: FastifyReply,
  scope: string,
): boolean {
  const cached = idempotency.get(scopedKey(request, scope));
  if (cached === null) {
    return false;
  }
  void reply.status(200).send(cached);
  return true;
}

function remember(idempotency: IdempotencyStore, request: FastifyRequest, data: unknown, scope: string): unknown {
  const body = { code: 0, message: 'ok', data };
  idempotency.put(scopedKey(request, scope), body);
  return body;
}

/**
 * Keep a client key local to the authenticated operation and account.
 * A user may own more than one account, and the same browser key must not
 * replay a result from another route or account.
 */
function operationScope(request: FastifyRequest, userId: string, acctId?: string): string {
  const path = request.url.split('?', 1)[0];
  return `${userId}:${request.method}:${path}:${acctId ?? '*'}`;
}

export function registerRoutes(app: FastifyInstance, deps: Deps): void {
  const { ledger, auth, idempotency } = deps;
  const allowLocalMutations = deps.allowLocalMutations ?? true;
  const localProjection = deps.localQuery ?? false;
  const requireTradeQuery = (): TradeQueryClient => {
    if (!deps.tradeQuery) {
      throw new ApiError(50304, '交易查询服务未连接，无法读取交易事实', 503);
    }
    return deps.tradeQuery;
  };
  const requireAccountQuery = (): TradeAccountQueryClient => {
    if (!deps.accountQuery) {
      throw new ApiError(50305, '持仓、资金查询服务尚未接入交易事实中心', 503);
    }
    return deps.accountQuery;
  };
  const requireOperationalQuery = (): TradeOperationalQueryClient => {
    if (!deps.operationalQuery) {
      throw new ApiError(50306, 'T0、风控和审计查询服务尚未接入交易事实中心', 503);
    }
    return deps.operationalQuery;
  };
  const localIdempotency = !deps.tradeManager;
  const replayLocal = (request: FastifyRequest, reply: FastifyReply, scope: string): boolean =>
    localIdempotency && replay(idempotency, request, reply, scope);
  const rememberResult = (request: FastifyRequest, data: unknown, scope: string): unknown =>
    localIdempotency ? remember(idempotency, request, data, scope) : { code: 0, message: 'ok', data };
  const requireWritePath = () => {
    if (!allowLocalMutations && !deps.tradeManager) {
      throw new ApiError(50302, '交易写入服务未连接，已禁止使用本地内存回退', 503);
    }
  };
  const requireT0WritePath = (operation: 'create' | 'action') => {
    const methodAvailable = operation === 'create' ? deps.tradeManager?.createT0 : deps.tradeManager?.t0Action;
    if (deps.tradeManager && !methodAvailable) {
      throw new ApiError(50303, 'T0 策略命令通道尚未接入，已禁止通过 BFF 本地写入', 503);
    }
    requireWritePath();
  };

  app.setErrorHandler((error, _request, reply) => {
    sendError(reply, error);
  });

  const guard = (request: FastifyRequest) =>
    auth.require(bearerToken(request.headers.authorization));

  const accountIds = (session: ReturnType<typeof guard>): string[] =>
    session.accounts.map((account) => account.acctId);

  app.get('/api/v1/market/bars', async (request, reply) => {
    try {
      guard(request);
      if (!deps.kline) throw new ApiError(50307, 'K线服务未配置', 503);
      const rawQuery = request.query as Record<string, unknown>;
      const queryValue = (key: string): string | undefined =>
        typeof rawQuery[key] === 'string' ? rawQuery[key] as string : undefined;
      const symbol = queryValue('symbol');
      const interval = queryValue('interval') ?? '1m';
      if (!symbol || !/^[A-Za-z0-9]{1,15}$/.test(symbol) ||
          !/^(1m|5m|30m|60m|1d)$/.test(interval)) {
        throw new ApiError(40001, '无效的股票代码或K线周期', 400);
      }
      const params = new URLSearchParams({ symbol, interval });
      for (const key of ['start_ns', 'end_ns']) {
        const value = queryValue(key);
        if (value !== undefined) {
          if (!/^[0-9]{1,19}$/.test(value) || BigInt(value) <= 0n || BigInt(value) >= 9000000000000000000n) {
            throw new ApiError(40001, '无效的时间戳', 400);
          }
          params.set(key, value); // Keep nanoseconds exact; never convert to Number.
        }
      }
      const startNs = queryValue('start_ns');
      const endNs = queryValue('end_ns');
      if (startNs && endNs && BigInt(endNs) <= BigInt(startNs)) {
        throw new ApiError(40001, '结束时间必须大于开始时间', 400);
      }
      const limit = queryValue('limit');
      if (limit !== undefined) {
        if (!/^[0-9]+$/.test(limit) || Number(limit) < 1 || Number(limit) > 50000) {
          throw new ApiError(40001, 'limit 必须为 1 到 50000', 400);
        }
        params.set('limit', limit);
      }
      try {
        ok(reply, await deps.kline.history(params));
      } catch {
        throw new ApiError(50307, 'K线服务暂不可用', 503);
      }
    } catch (caught) {
      sendError(reply, caught);
    }
  });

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

  app.get('/api/v1/boot', async (request, reply) => {
    try {
      const session = guard(request);
      const accounts = accountIds(session);
      const base = ledger.boot(accounts, false);
      const durableOrders = await requireTradeQuery().listOrders({ accountIds: accounts });
      ok(reply, { ...base, orders: durableOrders });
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
      const input = request.body as PlaceOrderRequest;
      auth.requireAccount(session, input?.acctId);
      requireWritePath();
      const scope = operationScope(request, session.userId, input.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      const keyHeader = request.headers['idempotency-key'];
      const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
        ? keyHeader
        : `http-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      const managerOrder = deps.tradeManager
        ? await deps.tradeManager.placeOrder(input, commandKey, session.name)
        : undefined;
      const order = managerOrder
        ? (deps.localQuery ? ledger.ingestGatewayOrder(managerOrder, session.name) : managerOrder)
        : ledger.placeOrder(input, session.name);
      void reply.status(200).send(rememberResult(request, order, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.delete('/api/v1/orders/:orderId', async (request, reply) => {
    try {
      const session = guard(request);
      requireWritePath();
      const { orderId } = request.params as { orderId: string };
      const current = await requireTradeQuery().getOrder(orderId, accountIds(session));
      auth.requireAccount(session, current.acctId);
      const scope = operationScope(request, session.userId, current.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      if (deps.tradeManager) {
        const keyHeader = request.headers['idempotency-key'];
        const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
          ? keyHeader
          : `cancel-${Date.now()}-${Math.random().toString(36).slice(2)}`;
        await deps.tradeManager.cancelOrder(orderId, commandKey, session.name, current.acctId);
      }
      if (!deps.tradeManager || deps.localQuery) ledger.cancelOrder(orderId, session.name);
      void reply.status(200).send(rememberResult(request, null, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/orders/cancel-batch', async (request, reply) => {
    try {
      const session = guard(request);
      const filter = request.body as CancelBatchFilter;
      requireWritePath();
      const requestedAccount = filter?.acctId;
      if (requestedAccount) auth.requireAccount(session, requestedAccount);
      const scope = operationScope(request, session.userId, requestedAccount);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      let managerCancelled = 0;
      if (deps.tradeManager) {
        const candidates = (await requireTradeQuery().listOrders({ acctId: requestedAccount, accountIds: accountIds(session) }))
          .filter((order) => order.status === 'submitted' || order.status === 'partial')
          .filter((order) => !filter.ids?.length || filter.ids.includes(order.orderId))
          .filter((order) => !filter.bizType || order.bizType === filter.bizType)
          .filter((order) => !filter.code || order.code === filter.code)
          .filter((order) => order.orderId.startsWith('GW-'))
          .map((order) => ({ orderId: order.orderId, acctId: order.acctId }));
        if (candidates.length > 0) {
          const keyHeader = request.headers['idempotency-key'];
          const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
            ? keyHeader
            : `cancel-batch-${Date.now()}-${Math.random().toString(36).slice(2)}`;
          const managerResult = await deps.tradeManager.cancelBatch(
            candidates.map((candidate) => candidate.orderId),
            commandKey,
            session.name,
            Object.fromEntries(candidates.map((candidate) => [candidate.orderId, candidate.acctId])),
          );
          if (managerResult.cancelled !== candidates.length) {
            throw new ApiError(20002, '交易管理器未能撤销全部委托', 502);
          }
          managerCancelled = managerResult.cancelled;
        }
      }
      const result = deps.tradeManager && !deps.localQuery
        ? { cancelled: managerCancelled }
        : ledger.cancelBatch(filter, session.name, accountIds(session));
      void reply.status(200).send(rememberResult(request, result, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/orders', async (request, reply) => {
    try {
      const session = guard(request);
      const query = request.query as { acctId?: string; status?: string };
      if (query.acctId) auth.requireAccount(session, query.acctId);
      const accounts = accountIds(session);
      const durable = await requireTradeQuery().listOrders({ ...query, accountIds: accounts });
      ok(reply, durable);
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/fills', async (request, reply) => {
    try {
      const session = guard(request);
      const query = request.query as { acctId?: string; date?: string };
      // 成交页如果没有显式账户，默认当前会话的首选账户；永远不返回会话范围外的数据。
      const acctId = query.acctId ?? session.accounts[0]?.acctId;
      if (acctId) auth.requireAccount(session, acctId);
      const accounts = accountIds(session);
      const durable = await requireTradeQuery().listFills({ ...query, acctId, accountIds: accounts });
      ok(reply, durable);
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/positions', async (request, reply) => {
    try {
      const session = guard(request);
      const { acct } = request.query as { acct?: string };
      const accountId = auth.requireAccount(session, acct);
      if (localProjection) {
        ok(reply, ledger.positions(accountId));
        return;
      }
      ok(reply, await requireAccountQuery().positions(accountId));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/parent-orders', async (request, reply) => {
    try {
      const session = guard(request);
      const { status } = request.query as { status?: ParentStatus };
      const accounts = accountIds(session);
      const durable = await requireTradeQuery().listParents({ status, accountIds: accounts });
      ok(reply, durable);
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/parent-orders/:parentId', async (request, reply) => {
    try {
      const session = guard(request);
      const { parentId } = request.params as { parentId: string };
      const durable = await requireTradeQuery().getParent(parentId, accountIds(session));
      auth.requireAccount(session, durable.parent.acctId);
      ok(reply, durable);
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/parent-orders', async (request, reply) => {
    try {
      const session = guard(request);
      const input = request.body as { acctId?: string };
      auth.requireAccount(session, input?.acctId);
      requireWritePath();
      if (deps.tradeManager && !deps.tradeManager.createParent) {
        throw new ApiError(50303, '母单命令通道尚未接入', 503);
      }
      // Validate before crossing the process boundary. A malformed request
      // must never create an orphan parent in trade-manager.
      ledger.validateCreateParent(request.body as never);
      const scope = operationScope(request, session.userId, input.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      const keyHeader = request.headers['idempotency-key'];
      const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
        ? keyHeader
        : `parent-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      let parent: ParentOrder;
      if (deps.tradeManager?.createParent) {
        const created = await deps.tradeManager.createParent(request.body as never, commandKey, session.name);
        if (deps.localQuery) {
          const createdParent = ledger.createParent(request.body as never, session.name, created.parentId);
          parent = ledger.markParentControlPending(createdParent.parentId);
        } else {
          ledger.registerGatewayEntityAccount(created.parentId, input.acctId!);
          const durable = await requireTradeQuery().getParent(created.parentId, accountIds(session));
          ledger.registerGatewayParent(durable.parent);
          parent = ledger.markParentControlPending(created.parentId);
        }
      } else {
        parent = ledger.createParent(request.body as never, session.name);
      }
      void reply.status(200).send(rememberResult(request, parent, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/parent-orders/:parentId/actions', async (request, reply) => {
    try {
      const session = guard(request);
      const { parentId } = request.params as { parentId: string };
      const body = request.body as { action: ParentAction } & Record<string, unknown>;
      const current = await requireTradeQuery().getParent(parentId, accountIds(session));
      if (!deps.localQuery) ledger.registerGatewayParent(current.parent);
      auth.requireAccount(session, current.parent.acctId);
      requireWritePath();
      if (deps.tradeManager && !deps.tradeManager.parentAction) {
        throw new ApiError(50303, '母单控制命令通道尚未接入', 503);
      }
      // Validate the local state and amend payload before forwarding to the
      // external strategy process, otherwise a rejected BFF request could
      // still mutate the live strategy.
      if (!canTransition(current.parent.status, body.action)) {
        throw new ApiError(40003, '非法状态迁移');
      }
      if (body.action === 'amend') {
        const remainingQty = Number(body.remainingQty);
        if (!Number.isInteger(remainingQty) || remainingQty <= 0) {
          throw new ApiError(40001, '剩余量必须为正整数');
        }
      }
      const scope = operationScope(request, session.userId, current.parent.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      // Apply the optimistic transition before crossing the process boundary.
      // A fast strategy CtrlAck can otherwise arrive between the trade-manager RPC
      // and this local update and be lost or immediately overwritten.
      const optimistic = ledger.parentAction(parentId, body.action, body, session.name);
      if (deps.tradeManager?.parentAction) {
        const keyHeader = request.headers['idempotency-key'];
        const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
          ? keyHeader
          : `parent-action-${Date.now()}-${Math.random().toString(36).slice(2)}`;
        // The REST contract expresses amend as a remaining quantity, while
        // strategy_engine's wire control carries the new total quantity.
        const commandParams = body.action === 'amend'
          ? { ...body, acctId: current.parent.acctId, remainingQty: Number(body.remainingQty) + current.parent.filledQty }
          : { ...body, acctId: current.parent.acctId };
        try {
          await deps.tradeManager.parentAction(parentId, body.action, commandParams, commandKey, session.name);
        } catch (caught) {
          // If a CtrlAck already settled the optimistic action, preserve that
          // authoritative result. Otherwise restore the full pre-action
          // snapshot, including amend quantity and signal parameters.
          if (ledger.getParent(parentId).parent.controlPending) ledger.rollbackParentControl(parentId);
          throw caught;
        }
      }
      const parent = deps.tradeManager?.parentAction ? ledger.getParent(parentId).parent : optimistic;
      void reply.status(200).send(rememberResult(request, parent, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/t0-instances', async (request, reply) => {
    try {
      const session = guard(request);
      const durable = await requireOperationalQuery().listT0Instances(accountIds(session));
      for (const instance of durable) ledger.registerGatewayT0Instance(instance);
      const live = new Map(ledger.listInstances(accountIds(session)).map((instance) => [instance.instanceId, instance]));
      ok(reply, durable.map((instance) => ({ ...instance, ...(live.get(instance.instanceId) ?? {}) })));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/t0-instances/:instanceId', async (request, reply) => {
    try {
      const session = guard(request);
      const { instanceId } = request.params as { instanceId: string };
      const detail = await requireOperationalQuery().getT0Detail(instanceId, accountIds(session));
      auth.requireAccount(session, detail.instance.acctId);
      ok(reply, ledger.mergeGatewayT0Detail(detail));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/t0-instances', async (request, reply) => {
    try {
      const session = guard(request);
      const input = request.body as CreateT0Request;
      auth.requireAccount(session, input?.acctId);
      requireWritePath();
      requireT0WritePath('create');
      // Run the same complete validation as the local projection before
      // creating a durable command in trade-manager.
      ledger.validateCreateInstance(input);
      const scope = operationScope(request, session.userId, input.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      const keyHeader = request.headers['idempotency-key'];
      const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
        ? keyHeader
        : `t0-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      let instance: ReturnType<Ledger['createInstance']>;
      if (deps.tradeManager?.createT0) {
        const anchorPrice = ledger.quote(input.code).last;
        // Trading days follow the host's configured exchange timezone. Using
        // UTC here would roll the strategy back to the prior day during the
        // local morning session (for example, Asia/Shanghai before 08:00).
        const now = new Date();
        const currentDay = `${now.getFullYear()}-${String(now.getMonth() + 1).padStart(2, '0')}-${String(now.getDate()).padStart(2, '0')}`;
        const managerInput: CreateT0Request = {
          ...input,
          params: {
            effectiveStartDate: currentDay,
            effectiveEndDate: currentDay,
            startTime: '09:30',
            endTime: '14:50',
            qtyPerLevel: 100,
            maxDeviationQty: 1_000,
            bandStepPpm: 10_000,
            bandLevels: 3,
            confidenceLowPpm: 600_000,
            confidenceHighPpm: 750_000,
            ...(input.params ?? {}),
            anchorPrice,
          },
        };
        const created = await deps.tradeManager.createT0(managerInput, commandKey, session.name);
        if (localProjection) {
          instance = ledger.createInstance(managerInput, session.name, created.instanceId);
          instance = ledger.markT0ControlPending(instance.instanceId, 'create');
          ledger.drainT0ControlAcks(instance.instanceId);
        } else {
          const detail = await requireOperationalQuery().getT0Detail(created.instanceId, accountIds(session));
          // Keep a read-only local mirror so asynchronous CtrlAck, reservation,
          // T0 signal and child report events can update the durable row before
          // the operational query projector catches up.
          instance = ledger.createInstance(managerInput, session.name, created.instanceId);
          instance = ledger.markT0ControlPending(instance.instanceId, 'create');
          ledger.drainT0ControlAcks(instance.instanceId);
          // The existence read also verifies that the manager committed the row.
          void detail;
        }
      } else {
        instance = ledger.createInstance(input, session.name);
      }
      void reply.status(200).send(rememberResult(request, instance, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.post('/api/v1/t0-instances/:instanceId/actions', async (request, reply) => {
    try {
      const session = guard(request);
      const { instanceId } = request.params as { instanceId: string };
      const body = request.body as { action: T0Action } & Record<string, unknown>;
      const { action } = body;
      const current = localProjection
        ? ledger.getInstance(instanceId)
        : await requireOperationalQuery().getT0Detail(instanceId, accountIds(session));
      if (!localProjection) ledger.registerGatewayT0Instance(current.instance);
      auth.requireAccount(session, current.instance.acctId);
      requireWritePath();
      requireT0WritePath('action');
      if (!canTransitionT0(current.instance.status, action)) {
        throw new ApiError(40003, '非法状态迁移');
      }
      if (ledger.hasPendingT0Action(instanceId)) {
        throw new ApiError(40901, 'T0 上一个动作仍在等待策略确认', 409);
      }
      const scope = operationScope(request, session.userId, current.instance.acctId);
      if (replayLocal(request, reply, scope)) {
        return;
      }
      const keyHeader = request.headers['idempotency-key'];
      const commandKey = typeof keyHeader === 'string' && keyHeader.length > 0
        ? keyHeader
        : `t0-action-${Date.now()}-${Math.random().toString(36).slice(2)}`;
      let instance;
      if (deps.tradeManager?.t0Action) {
        // Register the pending operation before the RPC so a fast strategy
        // event cannot arrive between durable dispatch and local projection.
        ledger.markT0ControlPending(instanceId, action);
        try {
          await deps.tradeManager.t0Action(instanceId, action, { ...body, acctId: current.instance.acctId }, commandKey, session.name);
        } catch (caught) {
          ledger.rollbackT0Control(instanceId);
          throw caught;
        }
        // A manager ACK confirms durable dispatch only. T0 RUNNING/PAUSED/
        // FINISHED is established by strategy events, so expose pending state
        // instead of fabricating a lifecycle transition in the BFF.
        instance = ledger.getInstance(instanceId).instance;
      } else {
        instance = ledger.instanceAction(instanceId, action, session.name);
      }
      void reply.status(200).send(rememberResult(request, instance, scope));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/risk-alerts', async (request, reply) => {
    try {
      const session = guard(request);
      ok(reply, await requireOperationalQuery().listRiskAlerts(accountIds(session)));
    } catch (caught) {
      sendError(reply, caught);
    }
  });

  app.get('/api/v1/audit-logs', async (request, reply) => {
    try {
      const session = guard(request);
      ok(reply, await requireOperationalQuery().listAuditLogs(accountIds(session)));
    } catch (caught) {
      sendError(reply, caught);
    }
  });
}
