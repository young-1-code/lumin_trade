import { describe, expect, test } from 'vitest';
import { buildKlineChartOption, buildMarketChartOption, buildMarketPoints } from './marketChart';

describe('marketChart', () => {
  test('builds weighted average and volume series from replay ticks', () => {
    const points = buildMarketPoints([
      { ts: 2, price: '1010000', qty: 200, side: 'sell', synthetic: true },
      { ts: 1, price: '1000000', qty: 100, side: 'buy', synthetic: true },
    ], {
      code: '600519', last: '1020000', prevClose: '1000000', changePpm: 20_000,
      bids: [], asks: [], ts: 3,
    });

    expect(points.map((point) => point.price)).toEqual([100, 101, 102]);
    expect(points[1].average).toBeCloseTo(100.6667, 4);
    expect(points[2].quantity).toBeNull();

    const option = buildMarketChartOption(points, 100);
    expect(option.series).toHaveLength(3);
    expect((option.series as Array<{ name?: string }>).map((series) => series.name)).toEqual([
      '价格', '样本均价', '样本量',
    ]);
  });

  test('builds exact-string K-line candles without using nanoseconds as a JS number', () => {
    const option = buildKlineChartOption([{
      symbol: '600519', interval: '5m', trading_day: '2026-11-26',
      bucket_start_ns: '1795656600000000001', bucket_end_ns: '1795656900000000001',
      open_e4: '100000', high_e4: '120000', low_e4: '90000', close_e4: '110000',
      volume: '9007199254740993', amount_e4: '99000000', source_seq_first: '1', source_seq_last: '2',
      status: 'normal', is_final: true, version: 2, updated_ts_ns: '1795656900000000001', quality: 'l1_snapshot',
    }]);
    expect(option.series).toHaveLength(2);
    expect((option.series as Array<{ data?: unknown[] }>)[0].data).toEqual([[10, 11, 9, 12]]);
    expect((option.series as Array<{ data?: unknown[] }>)[1].data).toEqual([9007199254740992]);
  });
});
