import { Tabs } from 'antd';
import { BIZ_TEXT } from '../shared/constants';
import type { BizType } from '../shared/types';
import { useSessionStore } from '../stores/session';
import OrderEntryPanel from '../features/order-entry/OrderEntryPanel';
import OrderTabs from '../features/order-entry/OrderTabs';
import OrderMarketPanel from '../features/quote/OrderMarketPanel';

const BIZ_TYPES: BizType[] = ['spot', 'margin', 'future'];

export default function OrderPage() {
  const bizType = useSessionStore((state) => state.bizType);
  const setBiz = useSessionStore((state) => state.setBiz);

  return (
    <div className="page order-page">
      <div className="page-heading">
        <div>
          <div className="page-eyebrow">交易工作台 / ORDER DESK</div>
          <h1>普通委托</h1>
          <p>快速完成现货、两融与期货下单，实时跟踪委托状态。</p>
        </div>
        <div className="page-heading-note">
          <span className="page-heading-dot" />
          <span>交易链路就绪</span>
        </div>
      </div>
      <Tabs
        className="biz-tabs"
        activeKey={bizType}
        onChange={(key) => setBiz(key as BizType)}
        items={BIZ_TYPES.map((key) => ({ key, label: BIZ_TEXT[key] }))}
      />
      <div className="order-layout">
        <OrderEntryPanel />
        <OrderMarketPanel />
      </div>
      <OrderTabs />
    </div>
  );
}
