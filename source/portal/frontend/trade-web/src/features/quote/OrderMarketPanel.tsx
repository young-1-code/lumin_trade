import { Select } from 'antd';
import type { EChartsOption } from 'echarts';
import { useMemo } from 'react';
import { useBoot } from '../../api/hooks';
import Chart from '../../components/Chart';
import { formatDateTime, formatPercent, formatPrice, signClass } from '../../shared/format';
import { useQuote, useTicks } from '../../stores/quoteHooks';
import { useUiStore } from '../../stores/ui';

function toNumber(raw: string): number {
  return Number(BigInt(raw)) / 10_000;
}

/** 行情概览：展示回放最新价和趋势，不承载盘口或实时成交承诺。 */
export default function OrderMarketPanel() {
  const { data: boot } = useBoot();
  const activeCode = useUiStore((state) => state.activeCode);
  const setActiveCode = useUiStore((state) => state.setActiveCode);
  const quote = useQuote(activeCode);
  const ticks = useTicks(activeCode);
  const codeInfo = boot?.codes.find((item) => item.code === activeCode);

  const values = useMemo(() => {
    const fromTicks = [...ticks].reverse().map((tick) => ({
      value: toNumber(tick.price),
      ts: tick.ts,
    }));
    if (fromTicks.length > 0) {
      return fromTicks;
    }
    return quote ? [{ value: toNumber(quote.last), ts: quote.ts }] : [];
  }, [quote, ticks]);

  const chartOption = useMemo<EChartsOption>(() => {
    const series = values.map((item) => item.value);
    const min = series.length > 0 ? Math.min(...series) : 0;
    const max = series.length > 0 ? Math.max(...series) : 1;
    const padding = Math.max((max - min) * 0.18, 0.01);
    return {
      animation: false,
      grid: { left: 8, right: 12, top: 12, bottom: 8, containLabel: true },
      tooltip: {
        trigger: 'axis',
        valueFormatter: (value) => Number(value).toFixed(2),
      },
      xAxis: {
        type: 'category',
        boundaryGap: false,
        data: values.map((_, index) => String(index + 1)),
        axisLabel: { show: false },
        axisLine: { show: false },
        axisTick: { show: false },
        splitLine: { show: false },
      },
      yAxis: {
        type: 'value',
        scale: true,
        min: Math.max(0, min - padding),
        max: max + padding,
        axisLabel: { color: '#94a3b8', fontSize: 10 },
        axisLine: { show: false },
        axisTick: { show: false },
        splitLine: { lineStyle: { color: '#edf1f7' } },
      },
      series: [
        {
          type: 'line',
          data: series,
          smooth: 0.25,
          showSymbol: false,
          lineStyle: { width: 2, color: '#2563eb' },
          areaStyle: { color: 'rgba(37, 99, 235, 0.12)' },
        },
      ],
    };
  }, [values]);

  const sign = signClass(quote?.changePpm ?? 0);
  const options = (boot?.codes ?? []).map((item) => ({
    value: item.code,
    label: `${item.code} ${item.name}`,
  }));

  return (
    <section className="order-market" data-testid="order-market">
      <div className="order-market-heading">
        <div>
          <span className="section-kicker">MARKET VIEW</span>
          <h2>行情概览</h2>
        </div>
        <span className="data-status">本地回放</span>
      </div>
      <div className="order-market-toolbar">
        <Select
          aria-label="行情代码"
          value={activeCode}
          options={options}
          onChange={setActiveCode}
          showSearch
          optionFilterProp="label"
          style={{ minWidth: 190 }}
        />
        <span className="market-replay-note">日线样本循环</span>
      </div>
      <div className="order-market-hero">
        <div>
          <div className="order-market-symbol">
            {codeInfo?.name ?? activeCode}
            <span>{activeCode}</span>
          </div>
          <div className={`order-market-last mono-number ${sign}`}>
            {quote ? formatPrice(quote.last) : '等待行情'}
          </div>
        </div>
        <div className={`order-market-change ${sign}`}>
          <strong className="mono-number">
            {quote ? formatPercent(quote.changePpm) : '—'}
          </strong>
          <span>相对上一根样本</span>
        </div>
      </div>
      <div className="order-market-stats">
        <div>
          <span>上一收盘</span>
          <strong className="mono-number">{quote ? formatPrice(quote.prevClose) : '—'}</strong>
        </div>
        <div>
          <span>最近更新</span>
          <strong className="mono-number">{quote ? formatDateTime(quote.ts) : '—'}</strong>
        </div>
        <div>
          <span>回放点数</span>
          <strong className="mono-number">{values.length}</strong>
        </div>
      </div>
      <div className="order-market-chart-heading">
        <span>回放趋势</span>
        <small>{values.length > 1 ? '最近更新序列' : '等待下一根样本'}</small>
      </div>
      <Chart option={chartOption} height={210} testId="order-market-chart" />
      <p className="order-market-footnote">仅展示本地样本趋势，未接入盘口和实时成交。</p>
    </section>
  );
}
