import websocket from '@fastify/websocket';
import type { FastifyInstance } from 'fastify';
import type { WebSocket } from 'ws';
import type { AuthService } from '../auth/authService.js';
import type { Ledger } from '../domain/ledger.js';
import type { PushGateway } from '../push/gateway.js';

interface Deps {
  ledger: Ledger;
  auth: AuthService;
  push: PushGateway;
  /** 测试里关掉行情定时推送。 */
  liveQuotes?: boolean;
  /** 行情推送间隔，回放实验可缩短到 1 秒。 */
  quoteIntervalMs?: number;
  /** 越权订阅等安全事件的审计出口，由路由层接到账本。 */
  onAudit?: (actor: string, action: string, target: string, detail: string, acctId?: string) => void;
}

interface ClientMessage {
  op?: string;
  topic?: string;
  lastSeq?: number;
  t?: number;
}

/** 行情推送间隔。设计是约 3 秒一笔节流。 */
const QUOTE_INTERVAL_MS = 3_000;

export async function registerPush(app: FastifyInstance, deps: Deps): Promise<void> {
  const { ledger, auth, push, liveQuotes = true, quoteIntervalMs = QUOTE_INTERVAL_MS, onAudit } = deps;
  await app.register(websocket);

  app.get('/ws', { websocket: true }, (socket: WebSocket, request) => {
    const token = (request.query as { token?: string }).token ?? '';
    let session;
    try {
      session = auth.consumeWsToken(token);
    } catch {
      socket.send(JSON.stringify({ op: 'error', code: 40002, message: 'WS token 无效或已过期' }));
      socket.close();
      return;
    }

    socket.send(
      JSON.stringify({ op: 'connected', sessionId: session.userId, serverTime: Date.now() }),
    );

    socket.on('message', (raw: Buffer) => {
      if (!auth.isActive(session)) {
        socket.send(JSON.stringify({ op: 'error', code: 40002, message: '会话已失效' }));
        push.drop(socket);
        socket.close();
        return;
      }
      let message: ClientMessage;
      try {
        message = JSON.parse(raw.toString()) as ClientMessage;
      } catch {
        return;
      }
      if (message.op === 'ping') {
        socket.send(JSON.stringify({ op: 'pong', t: message.t ?? Date.now() }));
        return;
      }
      if (message.op === 'subscribe' || message.op === 'resync') {
        const topic = message.topic ?? '';
        if (!topic || !push.authorize(session, topic, (value) => ledger.accountForTopic(value))) {
          socket.send(JSON.stringify({ op: 'error', topic, code: 40004, message: '无权订阅该主题' }));
          // Unknown topic/account names are attributed to the actor's first
          // authorized account so the security audit remains visible to the
          // actor without becoming a global cross-account record.
          const auditAccount = ledger.accountForTopic(topic) ?? session.accounts[0]?.acctId;
          onAudit?.(session.name, 'subscribe.denied', topic, '越权订阅', auditAccount);
          return;
        }
        push.subscribe(socket, topic, message.lastSeq ?? 0, () => auth.isActive(session));
        socket.send(JSON.stringify({ op: 'subscribed', topic }));
        return;
      }
      if (message.op === 'unsubscribe' && message.topic) {
        push.unsubscribe(socket, message.topic);
      }
    });

    socket.on('close', () => {
      push.drop(socket);
    });
  });

  if (!liveQuotes) {
    return;
  }
  // 行情定时跳。只推自选里的代码，订阅者由网关筛选。
  const timer = setInterval(() => {
    for (const code of ledger.watchlist()) {
      try {
        const { quote, tick } = ledger.tick(code);
        push.publish({ topic: `quote:${code}`, type: 'quote.snapshot', data: quote });
        if (tick) {
          push.publish({ topic: `quote:${code}`, type: 'quote.tick', data: tick });
        }
      } catch {
        // A production instance without a market source must remain quiet;
        // it must never synthesize a quote just to keep the socket busy.
      }
    }
  }, quoteIntervalMs);
  timer.unref();

  app.addHook('onClose', async () => {
    clearInterval(timer);
  });
}
