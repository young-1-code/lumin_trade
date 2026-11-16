import { describe, expect, test } from 'vitest';
import { Ledger } from '../src/domain/ledger.js';
import { MarketReplay, decimalToFixed } from '../src/replay/marketReplay.js';
import { MARKET_REPLAY_DATA } from '../src/replay/marketReplayData.js';

const SAMPLE = {
  TEST: {
    name: '测试标的',
    source: 'test',
    capturedAt: '2026-11-13',
    bars: [
      { date: '2026-01-01', open: '10.000', close: '10.000', high: '10.2', low: '9.8', volume: 100 },
      { date: '2026-01-02', open: '10.000', close: '10.250', high: '10.3', low: '9.9', volume: 120 },
    ],
  },
};

describe('MarketReplay', () => {
  test('converts decimal prices to four-decimal fixed-point strings', () => {
    expect(decimalToFixed('12')).toBe('120000');
    expect(decimalToFixed('12.345')).toBe('123450');
    expect(decimalToFixed('0.0001')).toBe('1');
    expect(() => decimalToFixed('12.34567')).toThrow();
  });

  test('advances the cursor and wraps at the end', () => {
    const replay = new MarketReplay(SAMPLE);
    const initial = replay.quote('TEST', 1);
    expect(initial?.last).toBe('100000');
    expect(replay.cursor('TEST')).toBe(0);

    const next = replay.tick('TEST', initial, 2);
    expect(next?.quote.last).toBe('102500');
    expect(next?.quote.prevClose).toBe('100000');
    expect(next?.tick).toMatchObject({ price: '102500', side: 'buy', synthetic: true });
    expect(replay.cursor('TEST')).toBe(1);

    const wrapped = replay.tick('TEST', next?.quote, 3);
    expect(wrapped?.quote.last).toBe('100000');
    expect(wrapped?.tick).toMatchObject({ price: '100000', side: 'sell', synthetic: true });
    expect(replay.cursor('TEST')).toBe(0);
  });

  test('returns no data for symbols without a captured series', () => {
    const replay = new MarketReplay(SAMPLE);
    expect(replay.quote('MISSING')).toBeUndefined();
    expect(replay.tick('MISSING', undefined)).toBeUndefined();
    expect(replay.cursor('MISSING')).toBe(-1);
  });

  test('ledger exposes a replay quote and a matching replay tick', () => {
    const ledger = new Ledger(undefined, { replay: new MarketReplay(MARKET_REPLAY_DATA) });
    const initial = ledger.quote('600519');
    const next = ledger.tick('600519');
    expect(next.quote.code).toBe('600519');
    expect(next.quote.last).not.toBe(initial.last);
    expect(next.tick?.price).toBe(next.quote.last);
  });
});
