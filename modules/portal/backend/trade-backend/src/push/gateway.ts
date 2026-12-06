import { KLINE_TOPIC } from '../gateway/klineClient.js';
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
  /**
   * K-line snapshots are authoritative state for a topic. Keep only the
   * latest one so a second browser can bootstrap from the same sequence as
   * the first browser without issuing a competing REST read.
   */
  private readonly snapshots = new Map<string, Envelope>();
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
    if (KLINE_TOPIC.test(topic)) return true;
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
    if (subs.size === 0) {
      this.subscriptions.delete(topic);
    }
  }

  /** 连接断开时清掉它的全部订阅。 */
  drop(socket: WebSocket): void {
    for (const [topic, subs] of this.subscriptions) {
      for (const sub of subs) {
        if (sub.socket === socket) {
          subs.delete(sub);
        }
      }
      if (subs.size === 0) {
        this.subscriptions.delete(topic);
      }
    }
  }

  publish(frame: PushFrame): Envelope {
    const seq = (this.cursors.get(frame.topic) ?? 0) + 1;
    this.cursors.set(frame.topic, seq);
    const envelope: Envelope = { seq, topic: frame.topic, type: frame.type, ts: Date.now(), data: frame.data };
    if (KLINE_TOPIC.test(frame.topic) && frame.type === 'bar.snapshot') {
      this.snapshots.set(frame.topic, envelope);
    }
    // K-line reconnects receive the cached snapshot plus a short update
    // replay. Do not retain the 2000-bar snapshot in this ring, but keeping
    // the small update tail prevents a second browser from missing a bar that
    // arrived after the cached snapshot was produced.
    if (!KLINE_TOPIC.test(frame.topic) || frame.type !== 'bar.snapshot') {
      const buffer = this.buffers.get(frame.topic) ?? [];
      buffer.push(envelope);
      if (buffer.length > BUFFER_LIMIT) {
        buffer.shift();
      }
      this.buffers.set(frame.topic, buffer);
    }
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

  snapshot(socket: WebSocket, topic: string, data: unknown, sequence = this.cursors.get(topic) ?? 0): number {
    const envelope: Envelope = { seq: sequence, topic, type: 'bar.snapshot', ts: Date.now(), data };
    this.snapshots.set(topic, envelope);
    this.send(socket, envelope);
    return envelope.seq;
  }

  cursor(topic: string): number {
    return this.cursors.get(topic) ?? 0;
  }

  snapshotSequence(topic: string): number | undefined {
    return this.snapshots.get(topic)?.seq;
  }

  /** Whether the retained update tail bridges a snapshot to the current state. */
  canReplay(topic: string, snapshotSequence: number): boolean {
    const buffer = this.buffers.get(topic);
    return !buffer?.length || snapshotSequence >= buffer[0].seq - 1;
  }

  /** Send the last authoritative snapshot, returning its sequence if present. */
  latestSnapshot(socket: WebSocket, topic: string): number | undefined {
    const snapshot = this.snapshots.get(topic);
    if (!snapshot) return undefined;
    this.send(socket, snapshot);
    return snapshot.seq;
  }

  forget(topic: string): void {
    this.buffers.delete(topic);
    this.snapshots.delete(topic);
    this.cursors.delete(topic);
    this.subscriptions.delete(topic);
  }

  private replay(socket: WebSocket, topic: string, lastSeq: number): void {
    for (const envelope of this.buffers.get(topic) ?? []) {
      if (envelope.seq > lastSeq) {
        this.send(socket, envelope);
      }
    }
  }

  private send(socket: WebSocket, envelope: Envelope): void {
    if (socket.bufferedAmount > 4 * 1024 * 1024) {
      socket.close(1013, 'slow consumer; reload history');
      this.drop(socket);
      return;
    }
    if (socket.readyState === socket.OPEN) {
      socket.send(JSON.stringify(envelope));
    }
  }
}
