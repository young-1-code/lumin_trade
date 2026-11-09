import { Card } from 'antd';
import { useUiStore } from '../stores/ui';
import OrderBook from '../features/quote/OrderBook';

export default function RightQuotePanel() {
  const activeCode = useUiStore((state) => state.activeCode);

  return (
    <aside className="right-quote-panel" data-testid="right-quote-panel">
      <Card size="small" title={`盘口 · ${activeCode}`} variant="borderless">
        <OrderBook code={activeCode} />
      </Card>
    </aside>
  );
}
