import type { WebSocket } from 'ws';
import type { Session } from '../auth/authService.js';
import type { Envelope } from '../domain/types.js';

/** 每个 topic 保留的最近帧数，供短时间重连差量回放。 */
const BUFFER_LIMIT = 200;

interface Subscription {
  socket: WebSocket;
  /** 该连接在这个 topic 上已确认的最大 seq。 */
  lastSeq: number;
  /** Session remains revocable after the one-time WS token is consumed. */
  active?: () => boolean;
}

export interface PushFrame {
  topic: string;
  type: string;
  data: unknown;
}

/**
 * 推送网关：订阅表、连接内序号、环形缓冲与差量回放。
 * seq 按 topic 单调递增，重连时客户端带 lastSeq，只补推其后的帧。
 */
export class PushGateway {
  private readonly buffers = new Map<string, Envelope[]>();
  private readonly cursors = new Map<string, number>();
  private readonly subscriptions = new Map<string, Set<Subscription>>();

  /** 账户级和实体级 topic 只能订阅会话拥有的账户；行情 topic 可公开订阅。 */
  authorize(
    session: Session,
    topic: string,
    accountForTopic?: (topic: string) => string | undefined,
  ): boolean {
    const owned = ['orders:', 'risk:', 'account:'];
    const prefix = owned.find((item) => topic.startsWith(item));
    if (prefix) {
      const acctId = topic.slice(prefix.length);
      return session.accounts.some((account) => account.acctId === acctId);
    }
    if (topic.startsWith('parent:') || topic.startsWith('t0:')) {
      const acctId = accountForTopic?.(topic);
      return Boolean(acctId && session.accounts.some((account) => account.acctId === acctId));
    }
    if (topic.startsWith('quote:')) {
      return true;
    }
    return false;
  }

  subscribe(socket: WebSocket, topic: string, lastSeq = 0, active?: () => boolean): void {
    let subs = this.subscriptions.get(topic);
    if (!subs) {
      subs = new Set();
      this.subscriptions.set(topic, subs);
    }
    const existing = [...subs].find((item) => item.socket === socket);
    if (existing) {
      existing.lastSeq = lastSeq;
      existing.active = active;
    } else {
      subs.add({ socket, lastSeq, active });
    }
    this.replay(socket, topic, lastSeq);
  }

  unsubscribe(socket: WebSocket, topic: string): void {
    const subs = this.subscriptions.get(topic);
    if (!subs) {
      return;
    }
    for (const sub of subs) {
      if (sub.socket === socket) {
        subs.delete(sub);
      }
    }
  }

  /** 连接断开时清掉它的全部订阅。 */
  drop(socket: WebSocket): void {
    for (const subs of this.subscriptions.values()) {
      for (const sub of subs) {
        if (sub.socket === socket) {
          subs.delete(sub);
        }
      }
    }
  }

  publish(frame: PushFrame): Envelope {
    const seq = (this.cursors.get(frame.topic) ?? 0) + 1;
    this.cursors.set(frame.topic, seq);
    const envelope: Envelope = { seq, topic: frame.topic, type: frame.type, ts: Date.now(), data: frame.data };
    const buffer = this.buffers.get(frame.topic) ?? [];
    buffer.push(envelope);
    if (buffer.length > BUFFER_LIMIT) {
      buffer.shift();
    }
    this.buffers.set(frame.topic, buffer);
    for (const sub of this.subscriptions.get(frame.topic) ?? []) {
      if (sub.active && !sub.active()) {
        this.drop(sub.socket);
        sub.socket.close();
        continue;
      }
      this.send(sub.socket, envelope);
      sub.lastSeq = seq;
    }
    return envelope;
  }

  private replay(socket: WebSocket, topic: string, lastSeq: number): void {
    for (const envelope of this.buffers.get(topic) ?? []) {
      if (envelope.seq > lastSeq) {
        this.send(socket, envelope);
      }
    }
  }

  private send(socket: WebSocket, envelope: Envelope): void {
    if (socket.readyState === socket.OPEN) {
      socket.send(JSON.stringify(envelope));
    }
  }
}
