import OrderEntryPanel from '../features/order-entry/OrderEntryPanel';
import OrderTabs from '../features/order-entry/OrderTabs';
import OrderMarketPanel from '../features/quote/OrderMarketPanel';

export default function OrderPage() {
  return (
    <div className="page order-page">
      <div className="order-layout">
        <OrderEntryPanel />
        <OrderMarketPanel />
      </div>
      <OrderTabs />
    </div>
  );
}
