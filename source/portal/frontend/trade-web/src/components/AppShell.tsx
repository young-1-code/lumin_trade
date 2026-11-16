import { Suspense, useEffect } from 'react';
import { Spin } from 'antd';
import { Outlet } from 'react-router-dom';
import { useBoot } from '../api/hooks';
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
  const syncAccounts = useSessionStore((state) => state.syncAccounts);
  const leftCollapsed = useUiStore((state) => state.leftCollapsed);
  const { data: boot } = useBoot();
  useRealtimeBridge(acctId);

  // A persisted session may predate newer account types. Refresh the account
  // pool from the authenticated boot payload so the type switcher can expose
  // newly added futures or other independent funding accounts immediately.
  useEffect(() => {
    if (boot?.accounts?.length) {
      syncAccounts(boot.accounts);
    }
  }, [boot?.accounts, syncAccounts]);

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
