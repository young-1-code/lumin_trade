import { Empty } from 'antd';
import { formatDateTime, formatPrice, formatQty } from '../../shared/format';
import { useTicks } from '../../stores/quoteHooks';

export default function TickList({ code }: { code: string }) {
  const ticks = useTicks(code);

  if (ticks.length === 0) {
    return <Empty image={Empty.PRESENTED_IMAGE_SIMPLE} description="等待逐笔成交" />;
  }

  const synthetic = ticks.some((tick) => tick.synthetic);

  return (
    <div className="tick-list">
      <div className="tick-list-head">
        <span>逐笔成交</span>
        {synthetic && <span className="tick-synthetic-hint">V1 合成</span>}
      </div>
      <div className="tick-header">
        <span>时间</span>
        <span>价格</span>
        <span>量</span>
        <span>向</span>
      </div>
      {ticks.map((tick, index) => (
        <div className="tick-row" key={`${tick.ts}-${index}`} data-testid="tick-row">
          <span className="mono-number">{formatDateTime(tick.ts)}</span>
          <span
            className={`mono-number ${tick.side === 'buy' ? 'text-up' : 'text-down'}`}
          >
            {formatPrice(tick.price)}
          </span>
          <span className="mono-number">{formatQty(tick.qty)}</span>
          <span className={tick.side === 'buy' ? 'text-up' : 'text-down'}>
            {tick.side === 'buy' ? '买' : '卖'}
          </span>
        </div>
      ))}
    </div>
  );
}
