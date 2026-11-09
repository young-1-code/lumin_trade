import { useMemo } from 'react';
import { BellOutlined, DownOutlined } from '@ant-design/icons';
import { Badge, Button, Dropdown, Menu, Select, Tag } from 'antd';
import { useLocation, useNavigate } from 'react-router-dom';
import { NAV_ITEMS, marketPhase } from '../shared/constants';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

export default function TopNav() {
  const navigate = useNavigate();
  const location = useLocation();
  const accounts = useSessionStore((state) => state.accounts);
  const acctId = useSessionStore((state) => state.acctId);
  const setAcct = useSessionStore((state) => state.setAcct);
  const user = useSessionStore((state) => state.user);
  const logout = useSessionStore((state) => state.logout);
  const unreadAlerts = useUiStore((state) => state.unreadAlerts);
  const clearAlerts = useUiStore((state) => state.clearAlerts);

  const selectedKey = useMemo(() => {
    const matched = NAV_ITEMS.find((item) => location.pathname.startsWith(item.path));
    return matched?.key ?? 'order';
  }, [location.pathname]);

  const phase = marketPhase();

  return (
    <header className="top-nav" data-testid="top-nav">
      <div className="brand">lumin 交易终端</div>
      <Select
        className="account-select"
        aria-label="账户"
        value={acctId ?? undefined}
        options={accounts.map((item) => ({ value: item.acctId, label: item.name }))}
        onChange={setAcct}
        variant="borderless"
      />
      <Menu
        className="main-menu"
        mode="horizontal"
        selectedKeys={[selectedKey]}
        items={NAV_ITEMS.map((item) => ({ key: item.key, label: item.label }))}
        onClick={({ key }) => {
          const target = NAV_ITEMS.find((item) => item.key === key);
          if (target) {
            navigate(target.path);
          }
        }}
      />
      <div className="top-nav-right">
        <Tag color={phase === '交易中' ? 'green' : 'default'}>{phase}</Tag>
        <Badge count={unreadAlerts} size="small">
          <Button
            type="text"
            aria-label="消息中心"
            icon={<BellOutlined />}
            onClick={() => {
              clearAlerts();
              navigate('/messages');
            }}
          />
        </Badge>
        <Dropdown
          menu={{
            items: [
              { key: 'messages', label: '消息中心' },
              { key: 'settings', label: '设置' },
              { key: 'logout', label: '退出登录' },
            ],
            onClick: ({ key }) => {
              if (key === 'logout') {
                logout();
                navigate('/login', { replace: true });
                return;
              }
              navigate(`/${key}`);
            },
          }}
        >
          <Button type="text">
            {user?.name ?? '未登录'} <DownOutlined />
          </Button>
        </Dropdown>
      </div>
    </header>
  );
}
