import { lazy, Suspense, type ReactElement } from 'react';
import { Navigate, Route, Routes } from 'react-router-dom';
import { Spin } from 'antd';
import AppShell from './components/AppShell';
import LoginPage from './pages/LoginPage';
import { useSessionStore } from './stores/session';

const OrderPage = lazy(() => import('./pages/OrderPage'));
const AlgoPage = lazy(() => import('./pages/AlgoPage'));
const T0Page = lazy(() => import('./pages/T0Page'));
const MessagesPage = lazy(() => import('./pages/MessagesPage'));
const SettingsPage = lazy(() => import('./pages/SettingsPage'));

function RequireAuth({ children }: { children: ReactElement }) {
  const token = useSessionStore((state) => state.token);
  if (!token) {
    return <Navigate to="/login" replace />;
  }
  return children;
}

function GuestOnly({ children }: { children: ReactElement }) {
  const token = useSessionStore((state) => state.token);
  return token ? <Navigate to="/order" replace /> : children;
}

export function AppRoutes() {
  return (
    <Routes>
      <Route
        path="/login"
        element={
          <GuestOnly>
            <LoginPage />
          </GuestOnly>
        }
      />
      <Route
        element={
          <RequireAuth>
            <AppShell />
          </RequireAuth>
        }
      >
        <Route path="/" element={<Navigate to="/order" replace />} />
        <Route
          path="/order"
          element={
            <Suspense fallback={<Spin className="route-loading" />}>
              <OrderPage />
            </Suspense>
          }
        />
        <Route
          path="/algo"
          element={
            <Suspense fallback={<Spin className="route-loading" />}>
              <AlgoPage />
            </Suspense>
          }
        />
        <Route
          path="/t0"
          element={
            <Suspense fallback={<Spin className="route-loading" />}>
              <T0Page />
            </Suspense>
          }
        />
        <Route
          path="/messages"
          element={
            <Suspense fallback={<Spin className="route-loading" />}>
              <MessagesPage />
            </Suspense>
          }
        />
        <Route
          path="/settings"
          element={
            <Suspense fallback={<Spin className="route-loading" />}>
              <SettingsPage />
            </Suspense>
          }
        />
      </Route>
      <Route path="*" element={<Navigate to="/order" replace />} />
    </Routes>
  );
}
