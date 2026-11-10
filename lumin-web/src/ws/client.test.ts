import { afterEach, beforeEach, describe, expect, test, vi } from 'vitest';
import type { Envelope } from '../shared/types';
import { WsClient } from './client';
import type { WsTransport } from './types';

class FakeTransport implements WsTransport {
  sent: unknown[] = [];
  connectCount = 0;
  closeCount = 0;
  private openCb: () => void = () => {};
  private messageCb: (message: unknown) => void = () => {};
  private closeCb: () => void = () => {};

  connect() {
    this.connectCount += 1;
  }

  send(message: unknown) {
    this.sent.push(message);
  }

  close() {
    this.closeCount += 1;
  }

  onOpen(cb: () => void) {
    this.openCb = cb;
  }

  onMessage(cb: (message: unknown) => void) {
    this.messageCb = cb;
  }

  onClose(cb: () => void) {
    this.closeCb = cb;
  }

  open() {
    this.openCb();
  }

  receive(message: unknown) {
    this.messageCb(message);
  }

  drop() {
    this.closeCb();
  }
}

const envelope = (
  topic: string,
  seq: number,
  type: Envelope['type'] = 'update',
): Envelope => ({ seq, topic, type, ts: seq, data: { seq } });

describe('WsClient', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });

  afterEach(() => {
    vi.useRealTimers();
  });

  test('subscribe sends topic and lastSeq; open re-sends tracked subscriptions', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();
    client.subscribe('quote:600519');

    expect(transport.sent).toContainEqual({
      op: 'subscribe',
      topic: 'quote:600519',
      lastSeq: 0,
    });

    transport.receive(envelope('quote:600519', 7));
    transport.drop();
    vi.advanceTimersByTime(500);
    transport.open();

    expect(transport.sent).toContainEqual({
      op: 'subscribe',
      topic: 'quote:600519',
      lastSeq: 7,
    });
  });

  test('swallows duplicates and requests resync on a gap', () => {
    const transport = new FakeTransport();
    const seen: number[] = [];
    const resyncs: Array<[string, number]> = [];
    const client = new WsClient({
      transport,
      onEnvelope: (env) => seen.push(env.seq),
      onResync: (topic, lastSeq) => resyncs.push([topic, lastSeq]),
    });
    client.connect();
    transport.open();
    client.subscribe('quote:600519');

    transport.receive(envelope('quote:600519', 1));
    transport.receive(envelope('quote:600519', 1));
    transport.receive(envelope('quote:600519', 3));

    expect(seen).toEqual([1, 3]);
    expect(resyncs).toEqual([['quote:600519', 1]]);
    expect(transport.sent).toContainEqual({
      op: 'resync',
      topic: 'quote:600519',
      lastSeq: 1,
    });
  });

  test('throttles repeated resync requests for the same topic', () => {
    const transport = new FakeTransport();
    const resyncs: Array<[string, number]> = [];
    const client = new WsClient({
      transport,
      onResync: (topic, lastSeq) => resyncs.push([topic, lastSeq]),
    });
    client.connect();
    transport.open();
    client.subscribe('quote:600519');

    transport.receive(envelope('quote:600519', 1));
    transport.receive(envelope('quote:600519', 3));
    transport.receive(envelope('quote:600519', 4));
    expect(resyncs).toHaveLength(1);

    vi.advanceTimersByTime(1_000);
    transport.receive(envelope('quote:600519', 5));
    expect(resyncs).toHaveLength(2);
  });

  test('detects a silent connection, closes and reconnects with backoff', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();

    vi.advanceTimersByTime(45_000);
    expect(transport.closeCount).toBe(1);

    vi.advanceTimersByTime(500);
    expect(transport.connectCount).toBe(2);
  });

  test('sends ping every 30 seconds while open', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();

    vi.advanceTimersByTime(30_000);
    expect(transport.sent).toContainEqual({ op: 'ping' });
  });

  test('keeps growing the backoff when a connection flaps immediately after opening', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();
    transport.drop();

    vi.advanceTimersByTime(500);
    expect(transport.connectCount).toBe(2);

    transport.open();
    transport.drop();
    vi.advanceTimersByTime(999);
    expect(transport.connectCount).toBe(2);
    vi.advanceTimersByTime(1);
    expect(transport.connectCount).toBe(3);
  });

  test('resets the backoff once a connection has stayed up', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();
    vi.advanceTimersByTime(10_000);
    transport.drop();

    vi.advanceTimersByTime(500);
    expect(transport.connectCount).toBe(2);
  });

  test('explicit close stops timers and does not reconnect', () => {
    const transport = new FakeTransport();
    const client = new WsClient({ transport });
    client.connect();
    transport.open();
    client.close();

    vi.advanceTimersByTime(120_000);
    expect(transport.connectCount).toBe(1);
    expect(client.getState()).toBe('closed');
  });
});
