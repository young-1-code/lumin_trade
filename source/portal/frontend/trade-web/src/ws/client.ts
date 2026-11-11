import type { Envelope } from '../shared/types';
import { nextBackoff } from './backoff';
import { SeqTracker } from './seqTracker';
import type { ConnectionState, WsTransport } from './types';

export interface WsClientOptions {
  transport: WsTransport;
  onEnvelope?: (envelope: Envelope) => void;
  onState?: (state: ConnectionState) => void;
  onResync?: (topic: string, lastSeq: number) => void;
  pingIntervalMs?: number;
  silenceMs?: number;
  /** 同一 topic 连续空洞时，resync 请求的最小间隔。 */
  resyncThrottleMs?: number;
}

interface ControlMessage {
  op: string;
  topic?: string;
  lastSeq?: number;
  [key: string]: unknown;
}

function isControl(message: unknown): message is ControlMessage {
  return typeof message === 'object' && message !== null && typeof (message as ControlMessage).op === 'string';
}

function isEnvelope(message: unknown): message is Envelope {
  if (typeof message !== 'object' || message === null) {
    return false;
  }
  const value = message as Partial<Envelope>;
  return typeof value.seq === 'number' && typeof value.topic === 'string' && typeof value.type === 'string';
}

/** 连接存活超过该阈值才视为“稳定”，复位重连退避，避免握手后立刻断开的抖动。 */
const STABLE_CONNECTION_MS = 10_000;

export class WsClient {
  private readonly transport: WsTransport;
  private readonly tracker = new SeqTracker();
  private readonly topics = new Set<string>();
  private readonly onEnvelope?: (envelope: Envelope) => void;
  private readonly onState?: (state: ConnectionState) => void;
  private readonly onResync?: (topic: string, lastSeq: number) => void;
  private readonly pingIntervalMs: number;
  private readonly silenceMs: number;
  private readonly resyncThrottleMs: number;
  private readonly resyncSentAt = new Map<string, number>();

  private state: ConnectionState = 'idle';
  private attempt = 0;
  private openedAt: number | null = null;
  private destroyed = false;
  private reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private pingTimer: ReturnType<typeof setInterval> | null = null;
  private silenceTimer: ReturnType<typeof setTimeout> | null = null;

  constructor(options: WsClientOptions) {
    this.transport = options.transport;
    this.onEnvelope = options.onEnvelope;
    this.onState = options.onState;
    this.onResync = options.onResync;
    this.pingIntervalMs = options.pingIntervalMs ?? 30_000;
    this.silenceMs = options.silenceMs ?? 45_000;
    this.resyncThrottleMs = options.resyncThrottleMs ?? 1_000;

    this.transport.onOpen(() => this.handleOpen());
    this.transport.onMessage((message) => this.handleMessage(message));
    this.transport.onClose(() => this.handleClose());
  }

  connect(): void {
    if (this.destroyed || this.state === 'open' || this.state === 'connecting') {
      return;
    }
    this.openTransport();
  }

  close(): void {
    this.destroyed = true;
    this.clearTimers();
    this.transport.close();
    this.setState('closed');
  }

  subscribe(topic: string): void {
    if (this.topics.has(topic)) {
      return;
    }
    this.topics.add(topic);
    if (this.state === 'open') {
      this.sendSubscribe(topic);
    }
  }

  unsubscribe(topic: string): void {
    if (!this.topics.delete(topic)) {
      return;
    }
    if (this.state === 'open') {
      this.transport.send({ op: 'unsubscribe', topic });
    }
  }

  getState(): ConnectionState {
    return this.state;
  }

  lastSeq(topic: string): number {
    return this.tracker.lastSeq(topic);
  }

  private openTransport(): void {
    this.setState('connecting');
    this.transport.connect();
  }

  private handleOpen(): void {
    if (this.destroyed) {
      return;
    }
    this.openedAt = Date.now();
    this.resyncSentAt.clear();
    this.setState('open');
    this.startTimers();
    for (const topic of this.topics) {
      this.sendSubscribe(topic);
    }
  }

  private handleMessage(message: unknown): void {
    if (this.destroyed) {
      return;
    }
    this.armSilence();
    if (isControl(message) && !isEnvelope(message)) {
      return;
    }
    if (!isEnvelope(message)) {
      return;
    }

    const result = this.tracker.accept(message);
    if (result === 'duplicate') {
      return;
    }
    if (result === 'gap') {
      const lastSeq = this.tracker.lastSeq(message.topic);
      // 差量补齐前，后续帧仍会持续判为空洞；节流避免每个空洞帧都发一次 resync。
      const now = Date.now();
      const lastSent = this.resyncSentAt.get(message.topic) ?? 0;
      if (now - lastSent >= this.resyncThrottleMs) {
        this.resyncSentAt.set(message.topic, now);
        this.onResync?.(message.topic, lastSeq);
        this.transport.send({ op: 'resync', topic: message.topic, lastSeq });
      }
    }
    this.onEnvelope?.(message);
  }

  private handleClose(): void {
    if (this.destroyed) {
      return;
    }
    this.noteDisconnect();
    this.clearTimers();
    this.setState('closed');
    this.scheduleReconnect();
  }

  /** 只有稳定存活过的连接才复位退避；抖动连接继续按指数增长。 */
  private noteDisconnect(): void {
    if (this.openedAt !== null && Date.now() - this.openedAt >= STABLE_CONNECTION_MS) {
      this.attempt = 0;
    }
    this.openedAt = null;
  }

  private sendSubscribe(topic: string): void {
    this.transport.send({
      op: 'subscribe',
      topic,
      lastSeq: this.tracker.lastSeq(topic),
    });
  }

  private scheduleReconnect(): void {
    if (this.destroyed || this.reconnectTimer !== null) {
      return;
    }
    const delay = nextBackoff(this.attempt);
    this.attempt += 1;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      if (!this.destroyed) {
        this.openTransport();
      }
    }, delay);
  }

  private startTimers(): void {
    this.clearTimers();
    this.pingTimer = setInterval(() => {
      this.transport.send({ op: 'ping' });
    }, this.pingIntervalMs);
    this.armSilence();
  }

  private armSilence(): void {
    if (this.silenceTimer !== null) {
      clearTimeout(this.silenceTimer);
    }
    this.silenceTimer = setTimeout(() => {
      this.silenceTimer = null;
      this.handleDeath();
    }, this.silenceMs);
  }

  private handleDeath(): void {
    if (this.destroyed) {
      return;
    }
    this.noteDisconnect();
    this.clearTimers();
    this.transport.close();
    this.setState('closed');
    this.scheduleReconnect();
  }

  private clearTimers(): void {
    if (this.pingTimer !== null) {
      clearInterval(this.pingTimer);
      this.pingTimer = null;
    }
    if (this.silenceTimer !== null) {
      clearTimeout(this.silenceTimer);
      this.silenceTimer = null;
    }
    if (this.reconnectTimer !== null) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
  }

  private setState(state: ConnectionState): void {
    if (this.state === state) {
      return;
    }
    this.state = state;
    this.onState?.(state);
  }
}
