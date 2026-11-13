import { useEffect, useMemo, useState, type Dispatch, type ReactNode, type SetStateAction } from 'react';
import { adminApi, type AdminOverview, type AdminApiError, type AdminUser } from './api/admin';
import LoginPage from './pages/LoginPage';

type View = 'dashboard' | 'accounts' | 'users' | 'risk' | 'emergency' | 'audit' | 'broker' | 'engine' | 'flow' | 'push' | 'alerts' | 'system' | 'quote' | 'config' | 'settings';
type Role = '管理员' | '风控岗';
type NavItem = { id: View; label: string; icon: string; count?: number; roles?: Role[] };

type Account = { product: string; id: string; broker: string; status: '正常' | '异常' | '冻结'; heartbeat: string; reconnect: number; permission: string };

const navGroups: { label: string; items: NavItem[] }[] = [
  { label: '工作空间', items: [{ id: 'dashboard', label: '工作台', icon: '▦' }] },
  { label: '基础配置 · 管理员', items: [{ id: 'accounts', label: '产品与账户', icon: '▥', roles: ['管理员'] }, { id: 'users', label: '用户与权限', icon: '♙', roles: ['管理员'] }, { id: 'settings', label: '系统参数', icon: '⚙', roles: ['管理员'] }] },
  { label: '风控与审计 · 风控岗', items: [{ id: 'risk', label: '风控与审批', icon: '⬡', roles: ['风控岗'] }, { id: 'emergency', label: '紧急管控', icon: '⚠', roles: ['风控岗'] }, { id: 'audit', label: '审计查询', icon: '▤', count: 2, roles: ['风控岗'] }] },
  { label: '运行监控 · 共用', items: [{ id: 'broker', label: '柜台连接', icon: '≡' }, { id: 'engine', label: '策略引擎', icon: '◉' }, { id: 'flow', label: '交易流水', icon: '⇄' }, { id: 'push', label: '推送通道', icon: '➜' }, { id: 'alerts', label: '告警中心', icon: '♢', count: 3 }] },
  { label: '系统监控 · 共用', items: [{ id: 'system', label: '服务与主机', icon: '▤' }, { id: 'quote', label: '行情源', icon: '⌁' }, { id: 'config', label: '配置下发', icon: '⇥', roles: ['管理员'] }] },
];

const accountsSeed: Account[] = [
  { product: '星河增强', id: 'LDP-100238', broker: 'LDP', status: '正常', heartbeat: '68 ms', reconnect: 0, permission: '现货 + 两融' },
  { product: '星河增强', id: 'LDP-100239', broker: 'LDP', status: '异常', heartbeat: '—', reconnect: 4, permission: '现货' },
  { product: '中性一号', id: 'CTP-90018', broker: 'CTP', status: '正常', heartbeat: '72 ms', reconnect: 1, permission: '期货' },
];

function Metric({ title, value, note, alert }: { title: string; value: string; note: string; alert?: boolean }) {
  return <article className={`metric${alert ? ' is-alert' : ''}`}><div className="metric-top"><span>{title}</span><span className={`status ${alert ? 'warn' : 'ok'}`}><i className="dot" />{alert ? '关注' : '正常'}</span></div><h2 className="num">{value}</h2><div className="metric-foot"><span>{note}</span><span className="trend">实时</span></div></article>;
}

function Panel({ title, description, action, onAction, children }: { title: string; description?: string; action?: string; onAction?: () => void; children: ReactNode }) {
  return <section className="panel"><div className="panel-head"><div><h2>{title}</h2>{description && <p>{description}</p>}</div>{action && <button className="link" type="button" onClick={onAction}>{action}<span aria-hidden="true"> →</span></button>}</div>{children}</section>;
}

function Dashboard({ accounts, overview, onRefresh, onNavigate, canNavigate, refreshing, lastRefreshAt }: { accounts: Account[]; overview: AdminOverview | null; onRefresh: () => void; onNavigate: (view: View) => void; canNavigate: (view: View) => boolean; refreshing: boolean; lastRefreshAt: Date | null }) {
  const fallbackAlerts = [{ level: 'danger', title: 'LDP-100239 柜台连接中断', text: '连续心跳超时，已自动重连 4 次', time: '10:31' }, { level: 'warn', title: '推送延迟 P99 接近告警线', text: '当前 287 ms / 告警线 300 ms', time: '10:28' }, { level: 'ok', title: '代码表版本已下发', text: '交易核心已订阅 codes-20261012-02', time: '10:12' }] as const;
  const alerts = overview ? overview.alerts.slice(0, 3).map((alert, index) => ({ level: alert.state === 'closed' || alert.state === 'resolved' ? 'ok' : index === 0 ? 'danger' : 'warn', title: alert.title ?? '运行告警', text: alert.detail ?? '请进入告警中心查看详情', time: '当前' })) : fallbackAlerts;
  const metrics = overview?.metrics;
  const snapshot = overview?.snapshotAt ? new Date(overview.snapshotAt).toLocaleTimeString('zh-CN', { hour12: false }) : '演示快照';
  const refreshedLabel = lastRefreshAt ? `最近同步 ${lastRefreshAt.toLocaleTimeString('zh-CN', { hour12: false })}` : '尚未同步';
  return <>
    <div className="page-head"><div><div className="eyebrow">OPERATIONS OVERVIEW</div><h1>工作台</h1><p>交易系统管控面。先处理异常，再查看稳定运行的链路。</p></div><div className="head-actions"><span className={`sync-state${overview?.stale ? ' stale' : ''}`}><i className="dot" />{overview?.stale ? '数据陈旧' : snapshot}<small>{refreshedLabel}</small></span><button className="btn" type="button" onClick={onRefresh} disabled={refreshing}><span className={refreshing ? 'spin' : undefined} aria-hidden="true">↻</span>{refreshing ? '同步中…' : '刷新快照'}</button></div></div>
    <section className="metrics"><Metric title="运行中资金账户" value={`${accounts.filter((a) => a.status === '正常').length} / ${accounts.length}`} note={`异常账户 ${accounts.filter((a) => a.status !== '正常').length} 个`} alert={accounts.some((a) => a.status !== '正常')} /><Metric title="未关闭告警" value={String(overview?.alerts.length ?? 3)} note="当前快照" alert={(overview?.alerts.length ?? 3) > 0} /><Metric title="执行中母单" value={metrics ? `${metrics.engines.running} / ${metrics.engines.total}` : '46'} note={metrics ? `子单 ${metrics.childRate} 笔/秒` : '8 个执行器运行'} /><Metric title="推送 P99" value={metrics ? `${metrics.push.p99Ms} ms` : '87 ms'} note="告警线 300 ms" /></section>
    <div className="metric-ok"><span><strong>行情源</strong> 主行情源正常</span><span><strong>策略引擎</strong> 8 / 8 运行</span><span><strong>交易日</strong> 2026-11-11</span></div>
    <div className="dashboard-grid"><Panel title="异常账户" description="只看通道非正常的资金账户" action={canNavigate('accounts') ? '全部账户' : undefined} onAction={() => onNavigate('accounts')}><div className="table-wrap">{accounts.some((a) => a.status !== '正常') ? <table className="data-table compact"><thead><tr><th>账户</th><th>通道</th><th>状态</th><th>重连</th></tr></thead><tbody>{accounts.filter((a) => a.status !== '正常').map((a) => <tr key={a.id}><td><strong>{a.product}</strong><small className="muted">{a.id}</small></td><td>{a.broker}</td><td><span className={`status ${a.status === '异常' ? 'danger' : 'warn'}`}><i className="dot" />{a.status}</span></td><td className="num">{a.reconnect}</td></tr>)}</tbody></table> : <div className="empty-state"><span className="empty-icon">✓</span><strong>所有账户运行正常</strong><span>没有需要处理的连接异常</span></div>}</div></Panel><Panel title="今日告警" description="未关闭告警" action={canNavigate('alerts') ? '告警中心' : undefined} onAction={() => onNavigate('alerts')}><div className="alert-list">{alerts.length ? alerts.map((a) => <div className="alert" key={a.title}><i className={`alert-bar ${a.level}`} /><div><strong>{a.title}</strong><p>{a.text}</p></div><time>{a.time}</time></div>) : <div className="empty-state"><span className="empty-icon">✓</span><strong>暂无未关闭告警</strong><span>系统会在异常时自动更新这里</span></div>}</div></Panel></div>
    <div className="bottom-grid"><Panel title="策略引擎" description={`母单执行器 ${metrics ? `${metrics.engines.running}/${metrics.engines.total}` : '8/8'} · 子单 ${metrics?.childRate ?? 320} 笔/秒`} action={canNavigate('engine') ? '引擎详情' : undefined} onAction={() => onNavigate('engine')}><div className="panel-body summary"><div><div className="summary-row"><span className="summary-label">执行器 / 执行中母单</span><strong className="summary-value num">{metrics ? `${metrics.engines.running} / ${metrics.engines.total}` : '8 / 8'} · 46 单</strong></div><div className="progress"><i style={{ width: `${metrics ? Math.round(metrics.engines.running / metrics.engines.total * 100) : 100}%` }} /></div></div><div><div className="summary-row"><span className="summary-label">推送 P99 / 告警线</span><strong className="summary-value num">{metrics?.push.p99Ms ?? 87} / 300 ms</strong></div><div className="progress"><i style={{ width: `${Math.min(100, Math.round((metrics?.push.p99Ms ?? 87) / 300 * 100))}%` }} /></div></div></div></Panel><Panel title="最近操作" description="只增不可删" action={canNavigate('audit') ? '进入审计' : undefined} onAction={() => onNavigate('audit')}><div className="panel-body">{(overview?.recentAudits.length ? overview.recentAudits.map((event) => ({ time: new Date(event.time).toLocaleTimeString('zh-CN', { hour12: false }), text: `${event.action} ${event.target}` })) : [{ time: '10:32', text: 'wangmin 刷新运行快照' }, { time: '10:12', text: 'zhangwei 提交风控阈值 v20261111-02' }, { time: '09:58', text: 'lina 复核代码表版本' }]).map((event) => <div className="event" key={`${event.time}-${event.text}`}><time>{event.time}</time><p>{event.text}</p></div>)}</div></Panel></div>
  </>;
}

function Accounts({ accounts, setAccounts }: { accounts: Account[]; setAccounts: Dispatch<SetStateAction<Account[]>> }) {
  const [search, setSearch] = useState(''); const [selected, setSelected] = useState(accounts[0]?.id ?? '');
  const rows = useMemo(() => accounts.filter((a) => `${a.product}${a.id}`.toLowerCase().includes(search.toLowerCase())), [accounts, search]);
  const current = accounts.find((a) => a.id === selected);
  return <><div className="page-head"><div><h1>产品与账户</h1><p>每个资金账户对应一条柜台连接。停用连接会冻结该账户交易，并要求另一角色复核。</p></div><div className="head-actions"><button className="btn">新建产品</button><button className="btn btn-primary" onClick={() => { const id = `LDP-${100240 + accounts.length}`; setAccounts((items) => [...items, { product: '新产品', id, broker: 'LDP', status: '正常', heartbeat: '70 ms', reconnect: 0, permission: '现货' }]); setSelected(id); }}>新建账户</button></div></div><div className="toolbar"><input className="grow" value={search} onChange={(e) => setSearch(e.target.value)} placeholder="搜索产品或资金账号" /></div><div className="split"><Panel title="资金账户" description={`${rows.length} 个账户`}><div className="table-wrap"><table className="data-table"><thead><tr><th>产品 / 账户</th><th>柜台</th><th>通道</th><th>权限</th></tr></thead><tbody>{rows.map((a) => <tr key={a.id} onClick={() => setSelected(a.id)} style={{ cursor: 'pointer', background: selected === a.id ? 'var(--fg-soft)' : undefined }}><td><strong>{a.product}</strong><small className="muted">{a.id}</small></td><td>{a.broker}</td><td><span className={`status ${a.status === '正常' ? 'ok' : a.status === '异常' ? 'danger' : 'warn'}`}><i className="dot" />{a.status}</span></td><td>{a.permission}</td></tr>)}</tbody></table></div></Panel><Panel title={current ? `${current.product} · 账户详情` : '账户详情'} description="选择一行查看柜台连接"><div className="panel-body">{current ? <div className="kv"><span>资金账号</span><b>{current.id}</b><span>柜台</span><b>{current.broker}</b><span>心跳</span><b>{current.heartbeat}</b><span>今日重连</span><b>{current.reconnect} 次</b><span>交易权限</span><b>{current.permission}</b></div> : <p className="empty">暂无账户</p>}<button className="btn" style={{ marginTop: 18 }} onClick={() => current && setAccounts((items) => items.map((a) => a.id === current.id ? { ...a, status: a.status === '冻结' ? '正常' : '冻结' } : a))}>{current?.status === '冻结' ? '恢复交易' : '冻结交易'}</button></div></Panel></div></>;
}

function GenericView({ view, role, onRefresh, refreshing }: { view: View; role: string; onRefresh: () => void; refreshing: boolean }) {
  const labels: Record<View, [string, string]> = { users: ['用户与权限', '账号、角色、动态口令与强制下线。'], risk: ['风控与审批', '六道闸阈值、禁买名单与审批流。'], emergency: ['紧急管控', '全局急停需要另一角色复核并输入密码。'], audit: ['审计查询', '操作审计、风控事件、导出留痕。'], broker: ['柜台连接', '按资金账户查看链路、心跳和今日重连。'], engine: ['策略引擎', '母单执行器可逐台暂停或恢复。'], flow: ['交易流水', '展开母单查看子单、委托和成交。'], push: ['推送通道', '观察推送链路与延迟分布。'], alerts: ['告警中心', '集中处理未关闭运行告警。'], system: ['服务与主机', '服务、主机与进程健康状态。'], quote: ['行情源', '主行情源与备用行情源状态。'], config: ['配置下发', '配置版本、目标和下发状态。'], dashboard: ['工作台', ''], accounts: ['产品与账户', ''], settings: ['系统参数', '行情源、推送告警线和交易日历由管理员直接保存。'] };
  const [title, description] = labels[view];
  const tabs: Record<string, string[]> = { accounts: ['资金账户', '柜台模板'], settings: ['系统参数', '代码表'], risk: ['风控阈值', '禁买名单与标的池', '审批流'], flow: ['母单', '子单', '委托', '成交'], audit: ['操作审计', '风控事件'] };
  const tabItems = tabs[view] ?? [];
  const [activeTab, setActiveTab] = useState(tabItems[0] ?? 'overview');
  useEffect(() => { setActiveTab(tabItems[0] ?? 'overview'); }, [view, tabItems.join('|')]);
  const rows: Record<string, { name: string; detail: string; state: string; tone: 'ok' | 'warn' | 'danger' }[]> = {
    users: [{ name: 'wangmin', detail: '管理员 · TOTP 已绑定', state: '在线', tone: 'ok' }, { name: 'zhangwei', detail: '风控岗 · TOTP 已绑定', state: '在线', tone: 'ok' }, { name: 'lina', detail: '风控岗 · 近 30 天未登录', state: '锁定', tone: 'warn' }],
    risk: [{ name: '单账户净买入限额', detail: '星河增强 · 500 万', state: '已生效', tone: 'ok' }, { name: '母单金额复核线', detail: '超过 100 万需双人复核', state: '待复核', tone: 'warn' }, { name: '禁买名单', detail: '12 只标的 · 最近更新 10:12', state: '已生效', tone: 'ok' }],
    broker: [{ name: 'LDP-100238', detail: 'LDP · 心跳 68 ms · 主', state: '正常', tone: 'ok' }, { name: 'LDP-100239', detail: 'LDP · 连续超时 · 已重连 4 次', state: '异常', tone: 'danger' }, { name: 'CTP-90018', detail: 'CTP · 心跳 72 ms · 主', state: '正常', tone: 'ok' }],
    engine: [{ name: 'executor-01 ~ 06', detail: '母单 38 · 子单 272 笔/秒', state: '运行', tone: 'ok' }, { name: 'executor-07', detail: '母单 8 · 子单 48 笔/秒', state: '运行', tone: 'ok' }, { name: 'executor-08', detail: '无挂载母单 · 最近重启 09:44', state: '暂停', tone: 'warn' }],
    alerts: [{ name: 'LDP-100239 柜台连接中断', detail: '连续心跳超时 · 10:31', state: '未关闭', tone: 'danger' }, { name: '推送延迟 P99 接近告警线', detail: '287 ms / 300 ms · 10:28', state: '未关闭', tone: 'warn' }, { name: '配置版本已下发', detail: '交易核心 · 10:12', state: '已确认', tone: 'ok' }],
    system: [{ name: 'trade-core', detail: '10.0.2.11 · CPU 34% · 内存 61%', state: '正常', tone: 'ok' }, { name: 'admin-api', detail: '10.0.2.12 · CPU 22% · 内存 48%', state: '正常', tone: 'ok' }, { name: 'quote-worker', detail: '10.0.2.13 · 最近重启 09:44', state: '关注', tone: 'warn' }],
    quote: [{ name: '主行情源', detail: '延迟 12 ms · 1,842,230 条/秒', state: '主用', tone: 'ok' }, { name: '备用行情源', detail: '延迟 19 ms · 已连接待命', state: '备用', tone: 'ok' }],
    config: [{ name: '风控阈值', detail: 'v20261111-02 · 交易核心', state: '待复核', tone: 'warn' }, { name: '代码表', detail: 'codes-20261111-03 · 全部节点', state: '已生效', tone: 'ok' }, { name: '推送配置', detail: 'push-20261111-01 · 推送网关', state: '已生效', tone: 'ok' }],
    audit: [{ name: '冻结账户', detail: 'wangmin · LDP-100239 · 10:30', state: '已复核', tone: 'ok' }, { name: '阈值提审', detail: 'zhangwei · v20261111-02 · 10:12', state: '待复核', tone: 'warn' }, { name: '登录失败', detail: 'lina · 10.0.9.23 · 09:56', state: '已记录', tone: 'danger' }],
    flow: [{ name: 'PO-20261111-0018', detail: '星河增强 · 买入 600,000 股 · 78%', state: '执行中', tone: 'ok' }, { name: 'PO-20261111-0017', detail: '中性一号 · 卖出 120 手 · 100%', state: '已完成', tone: 'ok' }],
    push: [{ name: '交易终端推送', detail: 'P99 87 ms · 连接 128', state: '正常', tone: 'ok' }, { name: '风控告警通道', detail: 'P99 287 ms · 连接 6', state: '关注', tone: 'warn' }],
  };
  const list = rows[view] ?? [{ name: '系统参数', detail: '当前环境配置已加载', state: '已生效', tone: 'ok' as const }];
  const restricted = (view === 'users' || view === 'settings' || view === 'config') && role !== '管理员';
  return <div id={`view-${view}`} data-od-id={`view-${view}`}><div className="page-head"><div><div className="eyebrow">{view === 'audit' ? 'COMPLIANCE' : 'CONTROL CENTER'}</div><h1>{title}</h1><p>{description}</p></div><div className="head-actions"><span className="sync-state"><i className="dot" />最近快照 <small>10:32 更新</small></span><button className="btn" type="button" onClick={onRefresh} disabled={refreshing}><span className={refreshing ? 'spin' : undefined} aria-hidden="true">↻</span>{refreshing ? '同步中…' : '刷新数据'}</button><button className="btn btn-primary" type="button" disabled={restricted}>新建配置</button></div></div>{restricted && <div className="permission-note"><span className="status warn"><i className="dot" />只读模式</span> 当前角色为风控岗，该页面的配置操作需要管理员权限。</div>}{tabItems.length > 0 && <div className="subnav" data-od-id={`${view}-subnav`} role="tablist" aria-label={`${title}分区`}>{tabItems.map((tab) => <button className={`sub-btn${activeTab === tab ? " active" : ""}`} key={tab} type="button" role="tab" aria-selected={activeTab === tab} onClick={() => setActiveTab(tab)}>{tab}</button>)}</div>}<section className="metrics"><Metric title="正常项" value={String(list.filter((item) => item.tone === 'ok').length)} note="当前快照" /><Metric title="关注项" value={String(list.filter((item) => item.tone !== 'ok').length)} note="需要处理" alert={list.some((item) => item.tone !== 'ok')} /><Metric title="最近更新" value="10:32" note="刚刚刷新" /></section><Panel title={title} description="数据来自管理端服务，当前展示最近快照"><div className="table-wrap"><table className="data-table"><thead><tr><th>对象</th><th>详情</th><th>状态</th><th>更新时间</th><th /></tr></thead><tbody>{list.map((item) => <tr key={item.name}><td><strong>{item.name}</strong></td><td className="muted">{item.detail}</td><td><span className={`status ${item.tone}`}><i className="dot" />{item.state}</span></td><td className="num">10:32</td><td><button className="text-button" type="button" disabled={restricted}>查看 / 处理</button></td></tr>)}</tbody></table></div></Panel></div>;
}

export default function App() {
  const [view, setView] = useState<View>('dashboard');
  const [role, setRole] = useState<Role>(adminApi.user?.role === 'risk' ? '风控岗' : '管理员');
  const [authenticated, setAuthenticated] = useState(Boolean(adminApi.token));
  const [authNotice, setAuthNotice] = useState('');
  const [stopped, setStopped] = useState(false);
  const [accounts, setAccounts] = useState(accountsSeed);
  const [overview, setOverview] = useState<AdminOverview | null>(null);
  const [refreshing, setRefreshing] = useState(false);
  const [lastRefreshAt, setLastRefreshAt] = useState<Date | null>(null);
  const [refreshError, setRefreshError] = useState('');
  const [serviceState, setServiceState] = useState<'demo' | 'online' | 'offline'>(adminApi.enabled && adminApi.token ? 'offline' : 'demo');
  const visibleGroups = useMemo(() => navGroups.map((group) => ({ ...group, items: group.items.filter((item) => !item.roles || item.roles.includes(role)) })).filter((group) => group.items.length > 0), [role]);
  const visibleItems = useMemo(() => visibleGroups.flatMap((group) => group.items), [visibleGroups]);

  const refresh = () => {
    setRefreshing(true);
    setRefreshError('');
    if (!adminApi.token) {
      setLastRefreshAt(new Date());
      setRefreshing(false);
      return;
    }
    Promise.all([adminApi.overview(), adminApi.brokerConnections()]).then(([nextOverview, rows]) => {
      setOverview(nextOverview);
      setAccounts(rows.map((a) => ({ product: a.productId, id: a.id, broker: a.broker, status: a.status === 'ok' ? '正常' : a.status === 'frozen' ? '冻结' : '异常', heartbeat: a.heartbeatMs == null ? '—' : `${a.heartbeatMs} ms`, reconnect: a.reconnects, permission: '—' })));
      setServiceState('online');
      setLastRefreshAt(new Date());
    }).catch((error: unknown) => {
      const apiError = error as AdminApiError;
      if (apiError.code === 40101 || apiError.status === 401) {
        adminApi.clearLocalSession();
        setAuthenticated(false);
        setAuthNotice('登录已失效，请重新登录');
        return;
      }
      setServiceState('offline');
      setRefreshError(error instanceof Error ? error.message : '管理端服务暂时不可用');
    }).finally(() => setRefreshing(false));
  };

  useEffect(() => { if (authenticated) refresh(); }, [authenticated]);
  useEffect(() => {
    if (!visibleItems.some((item) => item.id === view)) setView('dashboard');
  }, [role, view, visibleItems]);

  const canNavigate = (nextView: View) => visibleItems.some((item) => item.id === nextView);
  const navigate = (nextView: View) => { if (canNavigate(nextView)) setView(nextView); };
  const current = visibleItems.find((item) => item.id === view)?.label ?? '工作台';
  const handleLogin = (user: AdminUser) => {
    setRole(user.role === 'risk' ? '风控岗' : '管理员');
    setAuthenticated(true);
    setAuthNotice('');
    setRefreshError('');
    setServiceState('offline');
  };
  const handleLogout = async () => {
    try {
      await adminApi.logout();
    } catch {
      adminApi.clearLocalSession();
    }
    setAuthenticated(false);
    setAuthNotice('已退出登录');
  };
  if (!authenticated) return <LoginPage onSuccess={handleLogin} notice={authNotice} />;
  return <div className="shell"><aside className="sidebar"><div className="brand"><span className="brand-mark">l</span><div><strong>lumin</strong><small>运维管理后台</small></div></div><nav aria-label="主导航">{visibleGroups.map((group) => <div className="nav-group" key={group.label}><div className="nav-label">{group.label}</div>{group.items.map((item) => <button className={`nav-item${view === item.id ? ' active' : ''}`} key={item.id} type="button" aria-current={view === item.id ? 'page' : undefined} onClick={() => navigate(item.id)}><span aria-hidden="true" style={{ width: 16, textAlign: 'center' }}>{item.icon}</span>{item.label}{item.count && <span className="count">{item.count}</span>}</button>)}</div>)}</nav><div className="sidebar-foot">内网隔离 · 空闲 15 分钟锁定<code>admin.lumin.internal</code></div></aside><main className="main">{stopped && <div className="stop-banner" role="status">全局紧急停止已生效。交易核心停止收单，交易终端显示全站横幅。</div>}<header className="topbar"><div className="crumbs">运维管理后台 <span style={{ margin: '0 8px', color: 'var(--border)' }}>/</span> <strong>{current}</strong></div><select className="mobile-nav" aria-label="切换页面" value={view} onChange={(e) => navigate(e.target.value as View)}>{visibleItems.map((item) => <option key={item.id} value={item.id}>{item.label}</option>)}</select><div className="top-actions"><span className={`security-badge ${serviceState === 'offline' ? 'is-offline' : ''}`}><i className="dot pulse" />{stopped ? '已停止' : serviceState === 'online' ? '服务已连接' : serviceState === 'offline' ? '服务离线' : '演示数据'}</span><button className="btn btn-danger" type="button" onClick={() => setStopped(!stopped)}>{stopped ? '恢复运行' : '紧急停止'}</button><div className="user-menu"><div className="avatar">WM</div><div className="who"><strong>{adminApi.user?.id ?? 'wangmin'}</strong><select className="role-select" aria-label="当前角色" value={role} disabled><option>管理员</option><option>风控岗</option></select></div><button className="logout-button" type="button" onClick={handleLogout}>退出</button></div></div></header><div className="content">{refreshError && <div className="inline-error" role="alert"><span className="status danger"><i className="dot" />同步失败</span>{refreshError}<button className="link" type="button" onClick={refresh}>重试</button></div>}{view === 'dashboard' ? <Dashboard accounts={accounts} overview={overview} onRefresh={refresh} onNavigate={navigate} canNavigate={canNavigate} refreshing={refreshing} lastRefreshAt={lastRefreshAt} /> : view === 'accounts' ? <Accounts accounts={accounts} setAccounts={setAccounts} /> : <GenericView view={view} role={role} onRefresh={refresh} refreshing={refreshing} />}</div></main></div>;
}
