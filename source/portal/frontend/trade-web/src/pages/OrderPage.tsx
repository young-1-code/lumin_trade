import { useSessionStore } from '../stores/session';
import OrderEntryPanel from '../features/order-entry/OrderEntryPanel';
import OrderTabs from '../features/order-entry/OrderTabs';
import OrderMarketPanel from '../features/quote/OrderMarketPanel';

export default function OrderPage() {
  const account = useSessionStore((state) => state.accounts.find((item) => item.acctId === state.acctId));

  return (
    <div className="page order-page">
      <div className="page-heading">
        <div>
          <div className="page-eyebrow">交易工作台 / ORDER DESK</div>
          <h1>普通委托</h1>
          <p>按当前资金账号完成下单，实时跟踪委托状态。</p>
        </div>
        <div className="page-heading-note">
          <span className="page-heading-dot" />
          <span>{account?.name ?? '未选择资金账号'} · {account?.acctId ?? '—'}</span>
        </div>
      </div>
      <div className="order-layout">
        <OrderEntryPanel />
        <OrderMarketPanel />
      </div>
      <OrderTabs />
    </div>
  );
}
