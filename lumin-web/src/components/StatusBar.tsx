import { useEffect, useState } from 'react';
import { formatClock } from '../shared/format';
import { marketPhase } from '../shared/constants';
import { useUiStore } from '../stores/ui';

const CONN_TEXT: Record<string, string> = {
  idle: '未连接',
  connecting: '连接中',
  open: '已连接',
  closed: '已断开',
};

export default function StatusBar() {
  const connState = useUiStore((state) => state.connState);
  const holes = useUiStore((state) => state.holes);
  const [now, setNow] = useState(() => new Date());

  useEffect(() => {
    const timer = setInterval(() => setNow(new Date()), 1000);
    return () => clearInterval(timer);
  }, []);

  return (
    <footer className="status-bar" data-testid="status-bar">
      <span className={`conn-state conn-${connState}`}>
        <i className="conn-dot" />
        {CONN_TEXT[connState] ?? connState}
      </span>
      <span>市场：{marketPhase(now)}</span>
      <span>行情延迟：—</span>
      <span>序列空洞：{holes}</span>
      <span className="status-clock mono-number">{formatClock(now)}</span>
    </footer>
  );
}
