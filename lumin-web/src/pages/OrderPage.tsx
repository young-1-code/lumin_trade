import { Tabs } from 'antd';
import { BIZ_TEXT } from '../shared/constants';
import type { BizType } from '../shared/types';
import { useSessionStore } from '../stores/session';
import OrderEntryPanel from '../features/order-entry/OrderEntryPanel';
import OrderTabs from '../features/order-entry/OrderTabs';

const BIZ_TYPES: BizType[] = ['spot', 'margin', 'future'];

export default function OrderPage() {
  const bizType = useSessionStore((state) => state.bizType);
  const setBiz = useSessionStore((state) => state.setBiz);

  return (
    <div className="page order-page">
      <Tabs
        className="biz-tabs"
        activeKey={bizType}
        onChange={(key) => setBiz(key as BizType)}
        items={BIZ_TYPES.map((key) => ({ key, label: BIZ_TEXT[key] }))}
      />
      <div className="order-layout">
        <OrderEntryPanel />
        <OrderTabs />
      </div>
    </div>
  );
}
