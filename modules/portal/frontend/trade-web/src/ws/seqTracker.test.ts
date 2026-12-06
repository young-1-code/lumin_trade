import { describe, expect, test } from 'vitest';
import type { Envelope } from '../shared/types';
import { SeqTracker } from './seqTracker';

const env = (topic: string, seq: number, type: Envelope['type'] = 'update'): Envelope => ({
  seq,
  topic,
  type,
  ts: seq,
  data: {},
});

describe('SeqTracker', () => {
  test('K-line snapshot repairs gaps and permits a restarted BFF sequence', () => {
    const tracker = new SeqTracker();
    tracker.accept(env('kline:600519:5m', 20));
    expect(tracker.accept(env('kline:600519:5m', 40, 'bar.snapshot'))).toBe('ok');
    expect(tracker.accept(env('kline:600519:5m', 41, 'bar.update'))).toBe('ok');
    expect(tracker.accept(env('kline:600519:5m', 0, 'bar.snapshot'))).toBe('ok');
    expect(tracker.accept(env('kline:600519:5m', 1, 'bar.close'))).toBe('ok');
  });
  test('accepts consecutive sequences per topic', () => {
    const tracker = new SeqTracker();
    expect(tracker.accept(env('quote:A', 1))).toBe('ok');
    expect(tracker.accept(env('quote:A', 2))).toBe('ok');
    expect(tracker.accept(env('quote:A', 3))).toBe('ok');
    expect(tracker.lastSeq('quote:A')).toBe(3);
  });

  test('treats repeated and older sequences as duplicates', () => {
    const tracker = new SeqTracker();
    tracker.accept(env('orders:A1001', 1));
    tracker.accept(env('orders:A1001', 2));
    expect(tracker.accept(env('orders:A1001', 2))).toBe('duplicate');
    expect(tracker.accept(env('orders:A1001', 1))).toBe('duplicate');
    expect(tracker.lastSeq('orders:A1001')).toBe(2);
  });

  test('reports a gap without advancing lastSeq', () => {
    const tracker = new SeqTracker();
    tracker.accept(env('parent:P1', 1));
    tracker.accept(env('parent:P1', 2));
    expect(tracker.accept(env('parent:P1', 5))).toBe('gap');
    expect(tracker.lastSeq('parent:P1')).toBe(2);
  });

  test('a snapshot resets the topic sequence', () => {
    const tracker = new SeqTracker();
    tracker.accept(env('t0:T1', 1));
    tracker.accept(env('t0:T1', 5));
    expect(tracker.accept(env('t0:T1', 100, 'snapshot'))).toBe('ok');
    expect(tracker.lastSeq('t0:T1')).toBe(100);
    expect(tracker.accept(env('t0:T1', 101))).toBe('ok');
  });
});
