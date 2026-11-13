import { Suspense } from 'react';
import { Spin } from 'antd';
import { Outlet } from 'react-router-dom';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import { useRealtimeBridge } from '../ws/useRealtimeBridge';
import RiskAlertLayer from '../features/risk/RiskAlertLayer';
import LeftSidebar from './LeftSidebar';
import StatusBar from './StatusBar';
import TopNav from './TopNav';
import MarketTicker from './MarketTicker';

export default function AppShell() {
  const acctId = useSessionStore((state) => state.acctId);
  const leftCollapsed = useUiStore((state) => state.leftCollapsed);
  useRealtimeBridge(acctId);

  return (
    <div
      className={`app-shell${leftCollapsed ? ' is-collapsed' : ''}`}
      data-testid="app-shell"
    >
      <TopNav />
      <RiskAlertLayer />
      <LeftSidebar />
      <main className="app-main">
        <MarketTicker />
        <Suspense fallback={<Spin className="route-loading" />}>
          <Outlet />
        </Suspense>
      </main>
      <StatusBar />
    </div>
  );
}
