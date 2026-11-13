import { useMemo } from 'react';
import { BellOutlined, DownOutlined } from '@ant-design/icons';
import { Badge, Button, Dropdown, Menu, Select, Tag } from 'antd';
import { useLocation, useNavigate } from 'react-router-dom';
import { BIZ_TEXT, NAV_ITEMS, marketPhase } from '../shared/constants';
import { accountBizType } from '../shared/accounts';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

export default function TopNav() {
  const navigate = useNavigate();
  const location = useLocation();
  const accounts = useSessionStore((state) => state.accounts);
  const bizType = useSessionStore((state) => state.bizType);
  const setBiz = useSessionStore((state) => state.setBiz);
  const acctId = useSessionStore((state) => state.acctId);
  const user = useSessionStore((state) => state.user);
  const logout = useSessionStore((state) => state.logout);
  const unreadAlerts = useUiStore((state) => state.unreadAlerts);

  const selectedKey = useMemo(() => {
    const matched = NAV_ITEMS.find((item) => location.pathname.startsWith(item.path));
    return matched?.key ?? 'order';
  }, [location.pathname]);

  const phase = marketPhase();
  const currentAccount = accounts.find((item) => item.acctId === acctId);

  return (
    <header className="top-nav" data-testid="top-nav">
      <div className="brand">lumin 交易终端</div>
      <div className="account-type-switcher" aria-label="当前交易账号">
        <div className="account-type-switcher-topline">
          <span className="account-type-caption">当前交易类型</span>
          <Select
            className="account-select"
            aria-label="账号类型"
            value={bizType}
            options={[...new Set(accounts.map(accountBizType))].map((item) => ({
              value: item,
              label: BIZ_TEXT[item],
            }))}
            onChange={(next) => {
              setBiz(next);
            }}
            variant="borderless"
          />
        </div>
        <span className="account-type-account">
          已选资金账号：{currentAccount?.acctId ?? '—'}
        </span>
      </div>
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
            onClick={() => navigate('/messages')}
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
