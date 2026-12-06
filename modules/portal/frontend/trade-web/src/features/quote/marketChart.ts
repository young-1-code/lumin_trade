import type { EChartsOption } from 'echarts';
import { formatDateTime, formatPercent, formatPrice, formatQty } from '../../shared/format';
import type { KlineBar, Quote, QuoteTick } from '../../shared/types';

export interface MarketPoint {
  ts: number;
  price: number;
  average: number | null;
  quantity: number | null;
  side: QuoteTick['side'];
}

/** 均价只使用当前窗口里有样本量的点，快照补点不虚构成交量。 */
export function buildMarketPoints(ticks: QuoteTick[], quote?: Quote): MarketPoint[] {
  let totalQuantity = 0;
  let totalAmount = 0;
  const points: MarketPoint[] = [...ticks].reverse().map((tick) => {
    const price = Number(tick.price) / 10_000;
    const quantity = Number.isFinite(tick.qty) && tick.qty > 0 ? tick.qty : null;
    if (quantity !== null) {
      totalQuantity += quantity;
      totalAmount += price * quantity;
    }
    return {
      ts: tick.ts,
      price,
      quantity,
      average: totalQuantity > 0 ? totalAmount / totalQuantity : null,
      side: tick.side,
    };
  });
  const latest = points.at(-1);
  if (quote && (!latest || quote.ts > latest.ts)) {
    points.push({
      ts: quote.ts,
      price: Number(quote.last) / 10_000,
      quantity: null,
      average: totalQuantity > 0 ? totalAmount / totalQuantity : null,
      side: quote.changePpm >= 0 ? 'buy' : 'sell',
    });
  }
  return points;
}

const UP = '#cf1322';
const DOWN = '#389e0d';

export function buildMarketChartOption(points: MarketPoint[], referencePrice?: number): EChartsOption {
  const prices = points.map((point) => point.price);
  const reference = referencePrice && referencePrice > 0 ? referencePrice : points[0]?.price ?? 1;
  const min = Math.min(reference, ...prices);
  const max = Math.max(reference, ...prices);
  const span = Math.max(reference - min, max - reference, reference * 0.0003, 0.01) * 1.15;
  const axisMin = Math.max(0, reference - span);
  const axisMax = reference + span;
  const times = points.map((point) => formatDateTime(point.ts));
  const priceFormatter = (value: unknown) => formatPrice(String(Math.round(Number(value) * 10_000)));

  return {
    animation: false,
    grid: [
      { left: 52, right: 52, top: 10, height: 152 },
      { left: 52, right: 52, top: 186, bottom: 25 },
    ],
    tooltip: { trigger: 'axis', confine: true, axisPointer: { type: 'line' } },
    axisPointer: { link: [{ xAxisIndex: 'all' }] },
    xAxis: [
      { type: 'category', data: times, boundaryGap: false, show: false },
      {
        type: 'category', data: times, gridIndex: 1, boundaryGap: false,
        axisLabel: { color: '#94a3b8', fontSize: 10, hideOverlap: true, showMinLabel: true, showMaxLabel: true },
        axisLine: { lineStyle: { color: '#e2e8f0' } }, axisTick: { show: false },
      },
    ],
    yAxis: [
      {
        type: 'value', min: axisMin, max: axisMax, interval: (axisMax - axisMin) / 4,
        axisLabel: { fontSize: 10, color: (value?: string | number) => Number(value) > reference ? UP : Number(value) < reference ? DOWN : '#64748b', formatter: (value: number) => value.toFixed(2) },
        splitLine: { lineStyle: { color: '#e8eef5' } },
      },
      {
        type: 'value', position: 'right', min: axisMin, max: axisMax, interval: (axisMax - axisMin) / 4,
        axisLabel: { fontSize: 10, color: (value?: string | number) => Number(value) > reference ? UP : Number(value) < reference ? DOWN : '#64748b', formatter: (value: number) => formatPercent(Math.round((value / reference - 1) * 1_000_000)) },
        splitLine: { show: false },
      },
      {
        type: 'value', gridIndex: 1, min: 0, splitNumber: 2,
        axisLabel: { color: '#94a3b8', fontSize: 9, formatter: (value: number) => value >= 10_000 ? `${+(value / 10_000).toFixed(1)}万` : String(Math.round(value)) },
        splitLine: { lineStyle: { color: '#f1f5f9' } },
      },
    ],
    series: [
      {
        name: '价格', type: 'line', data: prices, showSymbol: points.length === 1,
        symbolSize: 4, lineStyle: { color: '#168df7', width: 1.8 }, itemStyle: { color: '#168df7' },
        areaStyle: { color: '#168df7', opacity: 0.07 },
        tooltip: { valueFormatter: priceFormatter },
        markLine: { silent: true, symbol: 'none', label: { show: false }, lineStyle: { color: '#cbd5e1', type: 'dashed', width: 1 }, data: [{ yAxis: reference }] },
      },
      {
        name: '样本均价', type: 'line', data: points.map((point) => point.average), showSymbol: false,
        lineStyle: { color: '#d99023', width: 1.6 }, itemStyle: { color: '#d99023' },
        tooltip: { valueFormatter: priceFormatter },
      },
      {
        name: '样本量', type: 'bar', xAxisIndex: 1, yAxisIndex: 2, barMaxWidth: 8,
        data: points.map((point) => ({ value: point.quantity, itemStyle: { color: point.side === 'buy' ? UP : DOWN, opacity: 0.8 } })),
        tooltip: { valueFormatter: (value) => value === null ? '—' : formatQty(Number(value)) },
      },
    ],
  };
}

/** Candlestick option for persisted K-lines. Nanoseconds are converted to
 * milliseconds only for the display axis; price/volume remain exact strings
 * until the chart library receives its numeric display values. */
export function buildKlineChartOption(bars: KlineBar[], referencePrice?: number): EChartsOption {
  const times = bars.map((bar) => formatDateTime(Number(BigInt(bar.bucket_start_ns) / 1_000_000n)));
  const candles = bars.map((bar) => [
    Number(bar.open_e4) / 10_000,
    Number(bar.close_e4) / 10_000,
    Number(bar.low_e4) / 10_000,
    Number(bar.high_e4) / 10_000,
  ]);
  const volumes = bars.map((bar) => Number(bar.volume));
  const values = bars.flatMap((bar) => [Number(bar.low_e4), Number(bar.high_e4)]).map((value) => value / 10_000);
  const reference = referencePrice && referencePrice > 0 ? referencePrice : values[0] ?? 1;
  const min = Math.min(reference, ...values);
  const max = Math.max(reference, ...values);
  const span = Math.max(reference - min, max - reference, reference * 0.0003, 0.01) * 1.15;
  return {
    animation: false,
    grid: [
      { left: 52, right: 52, top: 10, height: 152 },
      { left: 52, right: 52, top: 186, bottom: 25 },
    ],
    tooltip: { trigger: 'axis', confine: true, axisPointer: { type: 'line' } },
    xAxis: [
      { type: 'category', data: times, boundaryGap: false, show: false },
      { type: 'category', data: times, gridIndex: 1, boundaryGap: false,
        axisLabel: { color: '#94a3b8', fontSize: 10, hideOverlap: true, showMinLabel: true, showMaxLabel: true },
        axisLine: { lineStyle: { color: '#e2e8f0' } }, axisTick: { show: false } },
    ],
    yAxis: [
      { type: 'value', min: Math.max(0, reference - span), max: reference + span,
        axisLabel: { color: '#64748b', fontSize: 10, formatter: (value: number) => value.toFixed(2) },
        splitLine: { lineStyle: { color: '#e8eef5' } } },
      { type: 'value', gridIndex: 1, min: 0, splitNumber: 2,
        axisLabel: { color: '#94a3b8', fontSize: 9, formatter: (value: number) => value >= 10_000 ? `${+(value / 10_000).toFixed(1)}万` : String(Math.round(value)) },
        splitLine: { lineStyle: { color: '#f1f5f9' } } },
    ],
    series: [
      { name: 'K线', type: 'candlestick', data: candles,
        itemStyle: { color: UP, color0: DOWN, borderColor: UP, borderColor0: DOWN } },
      { name: '成交量', type: 'bar', xAxisIndex: 1, yAxisIndex: 1, barMaxWidth: 8, data: volumes,
        itemStyle: { color: '#168df7', opacity: 0.65 } },
    ],
  };
}
