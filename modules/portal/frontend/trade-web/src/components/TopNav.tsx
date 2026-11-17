import { useEffect, useMemo } from 'react';
import { BellOutlined, DownOutlined } from '@ant-design/icons';
import { Badge, Button, Dropdown, Menu, Select, Tag } from 'antd';
import { useLocation, useNavigate } from 'react-router-dom';
import { BIZ_TEXT, NAV_ITEMS, marketPhase } from '../shared/constants';
import { accountBizType } from '../shared/accounts';
import { api, apiMode } from '../api';
import { useBoot } from '../api/hooks';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

export default function TopNav() {
  const navigate = useNavigate();
  const location = useLocation();
  const accounts = useSessionStore((state) => state.accounts);
  const syncAccounts = useSessionStore((state) => state.syncAccounts);
  const bizType = useSessionStore((state) => state.bizType);
  const setBiz = useSessionStore((state) => state.setBiz);
  const acctId = useSessionStore((state) => state.acctId);
  const user = useSessionStore((state) => state.user);
  const logout = useSessionStore((state) => state.logout);
  const unreadAlerts = useUiStore((state) => state.unreadAlerts);
  const { data: boot } = useBoot();

  const accountPool = useMemo(() => {
    const byId = new Map((accounts ?? []).map((account) => [account.acctId, account]));
    for (const account of boot?.accounts ?? []) {
      byId.set(account.acctId, account);
    }
    return [...byId.values()];
  }, [accounts, boot?.accounts]);

  useEffect(() => {
    if (boot?.accounts?.length) {
      syncAccounts(boot.accounts);
    }
  }, [boot?.accounts, syncAccounts]);

  const selectedKey = useMemo(() => {
    const matched = NAV_ITEMS.find((item) => location.pathname.startsWith(item.path));
    return matched?.key ?? 'order';
  }, [location.pathname]);

  const phase = marketPhase();
  const currentAccount = accountPool.find((item) => item.acctId === acctId);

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
            options={[...new Set(accountPool.map(accountBizType))].map((item) => ({
              value: item,
              label: BIZ_TEXT[item],
            }))}
            onChange={(next) => {
              syncAccounts(accountPool);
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
        items={NAV_ITEMS.map((item) => ({
          key: item.key,
          label: item.label,
          className: `main-menu-item-${item.key}`,
        }))}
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
            onClick: async ({ key }) => {
              if (key === 'logout') {
                // Revoke the server session/WS token before dropping local
                // credentials. A network failure must not trap the user here.
                if (apiMode === 'real') {
                  try {
                    await api.logout();
                  } catch {
                    // Clear local credentials even when the server is down.
                  }
                }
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
