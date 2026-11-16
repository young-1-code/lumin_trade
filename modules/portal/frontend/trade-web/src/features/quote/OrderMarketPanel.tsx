import { useMemo } from 'react';
import { useBoot } from '../../api/hooks';
import Chart from '../../components/Chart';
import { formatDateTime, formatPercent, formatPrice, signClass } from '../../shared/format';
import { useQuote, useTicks } from '../../stores/quoteHooks';
import { useUiStore } from '../../stores/ui';
import { buildMarketChartOption, buildMarketPoints } from './marketChart';
import OrderBook from './OrderBook';

/** 行情概览：展示回放最新价、趋势和五档盘口，不承载实时行情承诺。 */
export default function OrderMarketPanel() {
  const { data: boot } = useBoot();
  const activeCode = useUiStore((state) => state.activeCode);
  const quote = useQuote(activeCode);
  const ticks = useTicks(activeCode);
  const codeInfo = boot?.codes.find((item) => item.code === activeCode);

  const points = useMemo(() => buildMarketPoints(ticks, quote), [quote, ticks]);
  const sign = signClass(quote?.changePpm ?? 0);
  const chartOption = useMemo(
    () => buildMarketChartOption(points, quote ? Number(quote.prevClose) / 10_000 : undefined),
    [points, quote?.prevClose],
  );
  const average = points[points.length - 1]?.average;
  const averageText = average == null ? '—' : formatPrice(String(Math.round(average * 10_000)));
  const difference = quote ? BigInt(quote.last) - BigInt(quote.prevClose) : null;
  const high = points.length ? Math.max(...points.map((point) => point.price)) : null;
  const low = points.length ? Math.min(...points.map((point) => point.price)) : null;
  const syntheticVolume = ticks.some((tick) => tick.synthetic);
  const quantityUnit = codeInfo?.market === 'CFFEX' ? '张' : '股';

  return (
    <section className="order-market" data-testid="order-market">
      <div className="order-market-heading">
        <div>
          <span className="section-kicker">MARKET VIEW</span>
          <div className="order-market-title-row">
            <h2>行情概览</h2>
            <span className="order-market-symbol-code">{activeCode || '—'}</span>
          </div>
        </div>
        <div className="order-market-heading-meta">
          <span className="market-replay-badge">
            <i aria-hidden="true" />
            样本回放
          </span>
          <span className="order-market-update">
            {quote ? `${formatDateTime(quote.ts)} 更新` : '等待行情'}
          </span>
        </div>
      </div>
      <div className="order-market-hero">
        <div className="order-market-current">
          <div className="order-market-symbol">
            <strong>{codeInfo?.name ?? activeCode ?? '未选择标的'}</strong>
            {codeInfo?.market && <span>{codeInfo.market}</span>}
          </div>
          <div className="order-market-price-row">
            <div className={`order-market-last mono-number ${sign}`}>
              {quote ? formatPrice(quote.last) : '等待行情'}
            </div>
            <span className="order-market-reference mono-number">
              参考价 {quote ? formatPrice(quote.prevClose) : '—'}
            </span>
          </div>
        </div>
        <div className="order-market-extremes">
          <div>
            <span>最高价</span>
            <strong className="mono-number text-up">
              {high !== null ? formatPrice(String(Math.round(high * 10_000))) : '—'}
            </strong>
          </div>
          <div>
            <span>最低价</span>
            <strong className="mono-number text-down">
              {low !== null ? formatPrice(String(Math.round(low * 10_000))) : '—'}
            </strong>
          </div>
        </div>
        <div className={`order-market-change ${sign}`}>
          <strong className="mono-number">
            {quote ? formatPercent(quote.changePpm) : '—'}
          </strong>
          <span className="mono-number">
            {difference !== null ? `${difference > 0n ? '+' : ''}${formatPrice(String(difference))}` : '—'}
          </span>
        </div>
      </div>
      <div className="order-market-quote-grid">
        <div className="order-market-chart-panel">
          <div className="order-market-chart-heading">
            <div className="order-market-chart-legend">
              <span className="market-legend-price">价格</span>
              <span className="market-legend-average">样本均价 <b className="mono-number">{averageText}</b></span>
            </div>
            <small>{points.length > 1 ? `${points.length} 个点` : '等待样本'}</small>
          </div>
          <div className="order-market-chart-frame">
            <span className="order-market-volume-label">{syntheticVolume ? '合成样本量' : '样本量'} / {quantityUnit}</span>
            <Chart option={chartOption} height={260} testId="order-market-chart" />
            {points.length === 0 && <div className="order-market-chart-empty">选择持仓或输入代码查看行情</div>}
          </div>
        </div>
        <div className="order-market-book-panel" data-testid="order-market-book">
          <div className="order-market-book-heading">
            <span>五档盘口</span>
            <small>数量 / {quantityUnit}</small>
          </div>
          <OrderBook code={activeCode} />
        </div>
      </div>
      <p className="order-market-footnote">本地样本 · 模拟五档盘口 · 均价按当前窗口样本量加权</p>
    </section>
  );
}
