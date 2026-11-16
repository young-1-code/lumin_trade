import { describe, expect, test } from 'vitest';
import { buildMarketChartOption, buildMarketPoints } from './marketChart';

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
});
