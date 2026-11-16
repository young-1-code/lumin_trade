import { afterEach, beforeEach, describe, expect, test, vi } from 'vitest';
import type { Quote } from '../shared/types';
import { createQuoteStore } from './quoteStore';

const quote = (code: string, last: string, ts: number): Quote => ({
  code,
  last,
  prevClose: last,
  changePpm: 0,
  bids: [],
  asks: [],
  ts,
});

describe('quoteStore', () => {
  beforeEach(() => {
    vi.useFakeTimers();
  });

  afterEach(() => {
    vi.useRealTimers();
  });

  test('coalesces 100 updates into one notification at 10Hz', () => {
    const store = createQuoteStore({ flushMs: 100 });
    const listener = vi.fn();
    store.subscribe(listener);

    for (let i = 0; i < 100; i += 1) {
      store.apply('600519', quote('600519', String(10_000 + i), i));
    }

    expect(listener).not.toHaveBeenCalled();
    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);
    expect(store.get('600519')?.last).toBe('10099');
    store.stop();
  });

  test('keeps the latest quote per code', () => {
    const store = createQuoteStore({ flushMs: 100 });
    store.apply('600519', quote('600519', '10001', 1));
    store.apply('000001', quote('000001', '20002', 2));
    store.apply('600519', quote('600519', '10003', 3));

    expect(store.get('600519')?.last).toBe('10003');
    expect(store.get('000001')?.last).toBe('20002');
    store.stop();
  });

  test('setFlushMs changes the notification cadence', () => {
    const store = createQuoteStore({ flushMs: 100 });
    const listener = vi.fn();
    store.subscribe(listener);

    store.setFlushMs(200);
    expect(store.getFlushMs()).toBe(200);

    store.apply('600519', quote('600519', '10001', 1));
    vi.advanceTimersByTime(199);
    expect(listener).not.toHaveBeenCalled();
    vi.advanceTimersByTime(1);
    expect(listener).toHaveBeenCalledTimes(1);
    store.stop();
  });

  test('keeps the newest 50 ticks per code, newest first', () => {
    const store = createQuoteStore({ flushMs: 100 });
    const listener = vi.fn();
    store.subscribe(listener);

    for (let i = 0; i < 55; i += 1) {
      store.pushTick('600519', {
        ts: i,
        price: String(10_000 + i),
        qty: 100,
        side: 'buy',
        synthetic: true,
      });
    }

    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);

    const ticks = store.ticks('600519');
    expect(ticks).toHaveLength(50);
    expect(ticks[0].ts).toBe(54);
    expect(ticks[49].ts).toBe(5);
    expect(store.ticks('000001')).toEqual([]);
    store.stop();
  });

  test('initializes the singleton with the persisted flush interval', async () => {
    localStorage.setItem(
      'lumin.prefs',
      JSON.stringify({
        state: {
          prefs: { defaultBiz: 'spot', quoteFlushMs: 500, confirmOrder: true },
        },
        version: 0,
      }),
    );
    vi.resetModules();

    const { quoteStore } = await import('./quoteStore');
    expect(quoteStore.getFlushMs()).toBe(500);
    quoteStore.stop();
  });

  test('stops the flush timer once the last subscriber leaves', () => {
    const store = createQuoteStore({ flushMs: 100 });
    const listener = vi.fn();
    const unsubscribe = store.subscribe(listener);

    store.apply('600519', quote('600519', '10001', 1));
    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);

    unsubscribe();
    expect(vi.getTimerCount()).toBe(0);

    store.apply('600519', quote('600519', '10002', 2));
    expect(vi.getTimerCount()).toBe(0);
    store.stop();
  });

  test('unsubscribe stops notifications; stop clears the timer', () => {
    const store = createQuoteStore({ flushMs: 100 });
    const listener = vi.fn();
    const unsubscribe = store.subscribe(listener);

    store.apply('600519', quote('600519', '10001', 1));
    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);

    unsubscribe();
    store.apply('600519', quote('600519', '10002', 2));
    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);

    store.stop();
    store.apply('600519', quote('600519', '10003', 3));
    vi.advanceTimersByTime(100);
    expect(listener).toHaveBeenCalledTimes(1);
  });
});
