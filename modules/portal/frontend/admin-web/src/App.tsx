import { useEffect, useRef, useState, type FormEvent, type ReactNode } from 'react';
import {
  adminApi,
  type AdminApiError,
  type ManagementAccount,
  type TradingAccount,
  type FundAccount,
  type TradeParent,
  type TradeOrder,
  type OpsIncident,
  type OpsMessage,
  type OpsDiagnosis,
  type OpsTimelineItem,
  type AdminServiceStatus,
} from './api/admin';
import LoginPage from './pages/LoginPage';
import ChangePasswordPage from './pages/ChangePasswordPage';

type View = 'management' | 'trading-accounts' | 'trades' | 'config' | 'ops';
type CustomerSection = 'customers' | 'funds';
type ConfigSection = 'settings' | 'dispatches' | 'services';
type TradeSection = 'split' | 't0' | 'direct';
const customerSections: Array<{ id: CustomerSection; label: string }> = [
  { id: 'customers', label: '客户账户' },
  { id: 'funds', label: '资金账号' },
];
const configSections: Array<{ id: ConfigSection; label: string }> = [
  { id: 'settings', label: '系统参数' },
  { id: 'dispatches', label: '配置下发' },
  { id: 'services', label: '服务状态' },
];
const tradeSections: Array<{ id: TradeSection; label: string }> = [
  { id: 'split', label: '拆单交易' },
  { id: 't0', label: 'T0 交易' },
  { id: 'direct', label: '普通委托' },
];
const nav = [
  { id: 'management' as View, label: '管理账号', icon: '♙' },
  { id: 'trading-accounts' as View, label: '客户管理端', icon: '▥' },
  { id: 'trades' as View, label: '交易管理', icon: '⇄' },
  { id: 'config' as View, label: '配置服务管理', icon: '⚙' },
  { id: 'ops' as View, label: 'OPS 运维监控', icon: '♢' },
];

function useRemote<T>(loader: () => Promise<T>, key: string) {
  const [data, setData] = useState<T | null>(null);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [tick, setTick] = useState(0);
  useEffect(() => {
    let alive = true;
    setLoading(true); setError('');
    loader().then((value) => alive && setData(value)).catch((e: unknown) => alive && setError(e instanceof Error ? e.message : '加载失败')).finally(() => alive && setLoading(false));
    return () => { alive = false; };
  }, [key, tick]);
  return { data, loading, error, reload: () => setTick((v) => v + 1) };
}
function time(value?: string | number | null) {
  if (!value) return '—';
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? String(value) : date.toLocaleString('zh-CN', { hour12: false });
}
function duration(value?: number) {
  if (!value) return '—';
  const mins = Math.round(value / 60000);
  return mins < 60 ? mins + ' 分钟' : Math.floor(mins / 60) + ' 小时 ' + (mins % 60) + ' 分钟';
}
function Panel({ title, description, className = '', children }: { title: string; description?: string; className?: string; children: ReactNode }) {
  return <section className={`panel ${className}`.trim()}><div className="panel-head"><div><h2>{title}</h2>{description && <p>{description}</p>}</div></div>{children}</section>;
}
function Head({ eyebrow, title, description, refresh, loading, action, onAction }: { eyebrow: string; title: string; description: string; refresh?: () => void; loading?: boolean; action?: string; onAction?: () => void }) {
  return <div className="page-head"><div><div className="eyebrow">{eyebrow}</div><h1>{title}</h1><p>{description}</p></div><div className="head-actions">{refresh && <button className="btn" type="button" onClick={refresh} disabled={loading}><span className={loading ? 'spin' : undefined}>↻</span>{loading ? '刷新中…' : '刷新数据'}</button>}{action && <button className="btn btn-primary" type="button" onClick={onAction}>{action}</button>}</div></div>;
}
function Badge({ value }: { value: string }) {
  const tone = ['正常', '在线', 'active', 'running', 'finished', 'filled', '已发送', 'acknowledged'].includes(value) ? 'ok' : ['陈旧', 'paused', 'partial', 'locked'].includes(value) ? 'warn' : ['失败', 'rejected', 'offline'].includes(value) ? 'danger' : 'warn';
  return <span className={'status ' + tone}><i className="dot" />{value}</span>;
}
function Feedback({ error, notice }: { error?: string; notice?: string }) {
  return <>{error && <div className="inline-error" role="alert"><Badge value="失败" />{error}</div>}{notice && <div className="permission-note"><Badge value="正常" />{notice}</div>}</>;
}
function Loading({ loading, error, retry }: { loading: boolean; error: string; retry: () => void }) {
  if (loading) return <div className="empty-state"><span className="spin">↻</span><span>正在加载数据…</span></div>;
  if (error) return <div className="empty-state"><strong>数据加载失败</strong><span>{error}</span><button className="btn" type="button" onClick={retry}>重试</button></div>;
  return null;
}

type OpsChatSession = {
  id: string;
  title: string;
  createdAt: string;
  updatedAt: string;
  messages: OpsMessage[];
};

const OPS_CHAT_SESSIONS_KEY = 'lumin-admin-ops-chat-sessions';

function opsChatStorageKey() {
  return `${OPS_CHAT_SESSIONS_KEY}:${adminApi.user?.id || 'anonymous'}`;
}

function newOpsChatSession(): OpsChatSession {
  const now = new Date().toISOString();
  return { id: `chat-${Date.now()}-${Math.random().toString(36).slice(2, 7)}`, title: '新对话', createdAt: now, updatedAt: now, messages: [] };
}

function readOpsChatSessions(): OpsChatSession[] {
  try {
    const value = JSON.parse(window.localStorage.getItem(opsChatStorageKey()) || '[]') as unknown;
    if (!Array.isArray(value)) return [];
    return value.filter((item): item is OpsChatSession => Boolean(item && typeof item === 'object' && typeof (item as OpsChatSession).id === 'string' && Array.isArray((item as OpsChatSession).messages))).map((item) => ({
      ...item,
      title: item.title || '新对话',
      createdAt: item.createdAt || new Date().toISOString(),
      updatedAt: item.updatedAt || item.createdAt || new Date().toISOString(),
      messages: item.messages.slice(-200),
    })).slice(0, 30);
  } catch {
    return [];
  }
}

function chatTitle(text: string) {
  const oneLine = text.replace(/\s+/g, ' ').trim();
  return oneLine.length > 24 ? `${oneLine.slice(0, 24)}…` : oneLine || '新对话';
}

function chatTime(value: string) {
  const date = new Date(value);
  if (Number.isNaN(date.getTime())) return '';
  return date.toLocaleTimeString('zh-CN', { hour: '2-digit', minute: '2-digit' });
}

function renderInlineMarkdown(value: string, keyPrefix: string): ReactNode[] {
  const pattern = /(`[^`\n]+`|\*\*[^*\n]+\*\*|__[^_\n]+__|~~[^~\n]+~~|\[[^\]]+\]\(https?:\/\/[^\s)]+\)|\*[^*\n]+\*|_[^_\n]+_)/g;
  const nodes: ReactNode[] = [];
  let cursor = 0;
  let match: RegExpExecArray | null;
  let index = 0;
  while ((match = pattern.exec(value))) {
    if (match.index > cursor) nodes.push(value.slice(cursor, match.index));
    const token = match[0];
    if (token.startsWith('`')) nodes.push(<code key={`${keyPrefix}-code-${index}`}>{token.slice(1, -1)}</code>);
    else if (token.startsWith('**') || token.startsWith('__')) nodes.push(<strong key={`${keyPrefix}-strong-${index}`}>{token.slice(2, -2)}</strong>);
    else if (token.startsWith('~~')) nodes.push(<del key={`${keyPrefix}-del-${index}`}>{token.slice(2, -2)}</del>);
    else if (token.startsWith('[')) {
      const link = token.match(/^\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)$/);
      if (link) nodes.push(<a key={`${keyPrefix}-link-${index}`} href={link[2]} target="_blank" rel="noreferrer">{link[1]}</a>);
      else nodes.push(token);
    } else nodes.push(<em key={`${keyPrefix}-em-${index}`}>{token.slice(1, -1)}</em>);
    cursor = match.index + token.length;
    index += 1;
  }
  if (cursor < value.length) nodes.push(value.slice(cursor));
  return nodes;
}

function splitMarkdownTableRow(line: string): string[] {
  const trimmed = line.trim().replace(/^\|/, '').replace(/\|$/, '');
  return trimmed.split('|').map((cell) => cell.trim());
}

function isMarkdownTableSeparator(line: string): boolean {
  return /^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)+\|?\s*$/.test(line);
}

function MarkdownContent({ value }: { value: string }) {
  const lines = value.replace(/\r\n?/g, '\n').split('\n');
  const blocks: ReactNode[] = [];
  let index = 0;
  let blockIndex = 0;
  const isStructuredLine = (line: string) => /^\s*(```|#{1,6}\s|[-*+]\s+|\d+[.)]\s+|>\s?|([-*_])(?:\s*\1){2,}\s*$)/.test(line);

  while (index < lines.length) {
    const line = lines[index];
    if (!line.trim()) { index += 1; continue; }

    if (/^\s*```/.test(line)) {
      const language = line.trim().slice(3).trim().split(/\s+/)[0] || '';
      const code: string[] = [];
      index += 1;
      while (index < lines.length && !/^\s*```/.test(lines[index])) { code.push(lines[index]); index += 1; }
      if (index < lines.length) index += 1;
      const languageClass = /^[a-zA-Z0-9_-]+$/.test(language) ? `language-${language}` : undefined;
      blocks.push(<pre key={`md-code-${blockIndex}`}><code className={languageClass}>{code.join('\n')}</code></pre>);
      blockIndex += 1;
      continue;
    }

    const heading = line.match(/^\s*(#{1,6})\s+(.+?)\s*#*\s*$/);
    if (heading) {
      const level = Math.min(6, heading[1].length);
      const Heading = `h${level}` as keyof JSX.IntrinsicElements;
      blocks.push(<Heading key={`md-heading-${blockIndex}`}>{renderInlineMarkdown(heading[2], `md-heading-${blockIndex}`)}</Heading>);
      blockIndex += 1; index += 1; continue;
    }

    if (index + 1 < lines.length && line.includes('|') && isMarkdownTableSeparator(lines[index + 1])) {
      const header = splitMarkdownTableRow(line);
      const rows: string[][] = [];
      index += 2;
      while (index < lines.length && lines[index].trim() && lines[index].includes('|')) { rows.push(splitMarkdownTableRow(lines[index])); index += 1; }
      blocks.push(<div className="chat-markdown-table-wrap" key={`md-table-${blockIndex}`}><table><thead><tr>{header.map((cell, cellIndex) => <th key={`md-th-${cellIndex}`}>{renderInlineMarkdown(cell, `md-th-${blockIndex}-${cellIndex}`)}</th>)}</tr></thead><tbody>{rows.map((row, rowIndex) => <tr key={`md-tr-${rowIndex}`}>{header.map((_, cellIndex) => <td key={`md-td-${rowIndex}-${cellIndex}`}>{renderInlineMarkdown(row[cellIndex] || '', `md-td-${blockIndex}-${rowIndex}-${cellIndex}`)}</td>)}</tr>)}</tbody></table></div>);
      blockIndex += 1;
      continue;
    }

    const unordered = line.match(/^\s*[-*+]\s+(.+)$/);
    const ordered = line.match(/^\s*\d+[.)]\s+(.+)$/);
    if (unordered || ordered) {
      const items: string[] = [];
      const orderedList = Boolean(ordered);
      while (index < lines.length) {
        const item = lines[index].match(orderedList ? /^\s*\d+[.)]\s+(.+)$/ : /^\s*[-*+]\s+(.+)$/);
        if (!item) break;
        items.push(item[1]); index += 1;
      }
      const List = orderedList ? 'ol' : 'ul';
      blocks.push(<List key={`md-list-${blockIndex}`}>{items.map((item, itemIndex) => <li key={`md-li-${itemIndex}`}>{renderInlineMarkdown(item, `md-li-${blockIndex}-${itemIndex}`)}</li>)}</List>);
      blockIndex += 1;
      continue;
    }

    const quote = line.match(/^\s*>\s?(.*)$/);
    if (quote) {
      const quoteLines: string[] = [];
      while (index < lines.length) {
        const item = lines[index].match(/^\s*>\s?(.*)$/);
        if (!item) break;
        quoteLines.push(item[1]); index += 1;
      }
      blocks.push(<blockquote key={`md-quote-${blockIndex}`}>{quoteLines.map((item, itemIndex) => <div key={`md-quote-line-${itemIndex}`}>{renderInlineMarkdown(item, `md-quote-${blockIndex}-${itemIndex}`)}</div>)}</blockquote>);
      blockIndex += 1;
      continue;
    }

    if (/^\s*([-*_])(?:\s*\1){2,}\s*$/.test(line)) {
      blocks.push(<hr key={`md-hr-${blockIndex}`} />);
      blockIndex += 1; index += 1; continue;
    }

    const paragraph: string[] = [line];
    index += 1;
    while (index < lines.length && lines[index].trim() && !isStructuredLine(lines[index]) && !(index + 1 < lines.length && lines[index].includes('|') && isMarkdownTableSeparator(lines[index + 1]))) {
      paragraph.push(lines[index]); index += 1;
    }
    blocks.push(<p key={`md-p-${blockIndex}`}>{paragraph.map((item, itemIndex) => <span key={`md-p-line-${itemIndex}`}>{itemIndex > 0 && <br />}{renderInlineMarkdown(item, `md-p-${blockIndex}-${itemIndex}`)}</span>)}</p>);
    blockIndex += 1;
  }

  return <div className="chat-markdown">{blocks}</div>;
}

function ManagementAccounts() {
  const resource = useRemote(() => adminApi.managementAccounts(), 'management-accounts');
  const [form, setForm] = useState({ login: '', password: '', totp: '000000' });
  const [busy, setBusy] = useState(''); const [error, setError] = useState(''); const [notice, setNotice] = useState('');
  const run = async (key: string, work: () => Promise<unknown>, msg: string) => { setBusy(key); setError(''); setNotice(''); try { await work(); setNotice(msg); resource.reload(); } catch (e) { setError(e instanceof Error ? e.message : '操作失败'); } finally { setBusy(''); } };
  const create = async (e: FormEvent) => { e.preventDefault(); if (form.login.trim().length < 2 || form.password.length < 6) { setError('账号至少 2 位，初始密码至少 6 位'); return; } await run('create', () => adminApi.createManagementAccount({ login: form.login.trim(), initialPassword: form.password, totp: form.totp }), '管理账号已创建'); setForm({ login: '', password: '', totp: '000000' }); };
  const rows = resource.data || [];
  return <><Head eyebrow="IDENTITY" title="管理账号" description="账号列表从管理库读取，创建后首次登录必须修改初始密码。" refresh={resource.reload} loading={resource.loading} action="创建管理账号" onAction={() => document.getElementById('management-form')?.scrollIntoView({ behavior: 'smooth', block: 'center' })} /><Feedback error={error || resource.error} notice={notice} /><div className="split"><Panel title="账号列表" description={rows.length + ' 个管理账号'}><Loading loading={resource.loading} error={resource.error} retry={resource.reload} />{!resource.loading && !resource.error && <div className="table-wrap"><table className="data-table"><thead><tr><th>账号</th><th>状态</th><th>初始密码</th><th>创建时间</th><th>最近登录</th><th>操作</th></tr></thead><tbody>{rows.map((account: ManagementAccount) => <tr key={account.id}><td><strong>{account.id}</strong><small className="muted">{account.role === 'risk' ? '风控账号' : '管理账号'}</small></td><td><Badge value={account.status === 'active' ? '正常' : '锁定'} /></td><td className="muted">{account.passwordChangeRequired ? '待修改' : '已修改'}</td><td className="muted">{time(account.createdAt)}</td><td className="muted">{time(account.lastLoginAt)}</td><td><div className="inline"><button className="text-button" type="button" disabled={busy === account.id} onClick={() => run(account.id, () => adminApi.updateManagementAccount(account.id, { status: account.status === 'active' ? 'locked' : 'active' }), account.status === 'active' ? '账号已锁定' : '账号已启用')}>{account.status === 'active' ? '锁定' : '启用'}</button><button className="text-button" type="button" onClick={() => run(account.id, () => adminApi.kickManagementAccount(account.id), '会话已下线')}>强制下线</button><button className="text-button danger-text" type="button" disabled={account.id === 'root'} onClick={() => { if (window.confirm('确认删除管理账号 ' + account.id + '？')) void run(account.id, () => adminApi.deleteManagementAccount(account.id), '管理账号已删除'); }}>删除</button></div></td></tr>)}</tbody></table>{!rows.length && <div className="empty-state"><strong>暂无管理账号</strong><span>管理库中还没有管理账号</span></div>}</div>}</Panel><Panel title="创建管理账号" description="创建后首次登录必须修改初始密码，本地 TOTP 使用 000000"><form id="management-form" className="panel-body" onSubmit={create}><div className="field"><label htmlFor="management-login">登录账号</label><input id="management-login" value={form.login} onChange={(e) => setForm({ ...form, login: e.target.value })} placeholder="例如 operator01" /></div><div className="field"><label htmlFor="management-password">初始密码</label><input id="management-password" type="password" value={form.password} onChange={(e) => setForm({ ...form, password: e.target.value })} placeholder="至少 6 位" /></div><div className="field"><label htmlFor="management-totp">动态验证码</label><input id="management-totp" inputMode="numeric" maxLength={6} value={form.totp} onChange={(e) => setForm({ ...form, totp: e.target.value.replace(/\D/g, '').slice(0, 6) })} /></div><button className="btn btn-primary" type="submit" disabled={busy === 'create'}>{busy === 'create' ? '创建中…' : '创建账号'}</button></form></Panel></div></>;
}

function TradingAccounts({ section }: { section: CustomerSection }) {
  const trading = useRemote(() => adminApi.tradingAccounts(), 'trading-accounts');
  const funds = useRemote(() => adminApi.fundAccounts(), 'fund-accounts');
  const [selectedId, setSelectedId] = useState('');
  const [name, setName] = useState('');
  const [chosen, setChosen] = useState<string[]>([]);
  const [fundForm, setFundForm] = useState({ id: '', broker: 'LDP', productId: 'P001' });
  const [showFund, setShowFund] = useState(false);
  const [showCreate, setShowCreate] = useState(false);
  const [busy, setBusy] = useState('');
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const rows = trading.data || [];
  const current = rows.find((item) => item.id === selectedId) || rows[0];
  useEffect(() => {
    if (current) { setSelectedId(current.id); setChosen(current.fundAccountIds); }
  }, [current?.id]);
  const refresh = () => { trading.reload(); funds.reload(); };
  const run = async (key: string, work: () => Promise<unknown>, msg: string) => {
    setBusy(key); setError(''); setNotice('');
    try { await work(); setNotice(msg); refresh(); }
    catch (e) { setError(e instanceof Error ? e.message : '操作失败'); }
    finally { setBusy(''); }
  };
  const create = async (e: FormEvent) => {
    e.preventDefault();
    if (!name.trim()) { setError('请输入客户账户名称'); return; }
    await run('create', () => adminApi.createTradingAccount({ name: name.trim(), fundAccountIds: chosen }), '客户账户已创建');
    setName(''); setChosen([]); setShowCreate(false);
  };
  const createFund = async (e: FormEvent) => {
    e.preventDefault();
    if (!fundForm.id.trim()) { setError('请输入资金账号'); return; }
    await run('fund', () => adminApi.createFundAccount(fundForm), '资金账号已创建');
    setFundForm({ id: '', broker: 'LDP', productId: 'P001' }); setShowFund(false);
  };
  const bind = () => current && void run('bind', () => adminApi.bindFundAccounts(current.id, chosen), '资金账号绑定已更新');
  const sectionInfo = section === 'customers'
    ? { eyebrow: 'CUSTOMER ACCOUNTS', title: '客户账户', description: '创建客户账户、停用账户，并绑定多个交易资金账号。' }
    : { eyebrow: 'FUND ACCOUNTS', title: '资金账号', description: '统一维护柜台资金账号，查看可用状态并供客户账户绑定。' };
  return <>
    <Head eyebrow={sectionInfo.eyebrow} title={sectionInfo.title} description={sectionInfo.description} refresh={refresh} loading={trading.loading || funds.loading} action={section === 'customers' ? (showCreate ? '收起客户账户表单' : '创建客户账户') : (showFund ? '收起资金账号表单' : '新建资金账号')} onAction={() => section === 'customers' ? setShowCreate((value) => !value) : setShowFund((value) => !value)} />
    <Feedback error={error || trading.error || funds.error} notice={notice} />
    {section === 'customers' && <>
      {showCreate && <form className="panel panel-body inline-form" onSubmit={create}><div className="field"><label htmlFor="customer-name-create">客户账户名称</label><input id="customer-name-create" value={name} onChange={(e) => setName(e.target.value)} placeholder="例如 星河增强客户账户" /></div><button className="btn btn-primary" type="submit" disabled={busy === 'create'}>保存客户账户</button></form>}
      <div className="split customer-account-layout">
        <Panel title="客户账户" description={rows.length + ' 个客户账户'}>
          <Loading loading={trading.loading} error={trading.error} retry={trading.reload} />
          {trading.data && <div className="account-list">{rows.map((account: TradingAccount) => <button className={'account-row' + (current?.id === account.id ? ' selected' : '')} type="button" key={account.id} onClick={() => setSelectedId(account.id)}><span className="account-row-icon">↗</span><span><strong>{account.name}</strong><small>{account.id} · {account.fundAccountIds.length} 个资金账号</small></span><Badge value={account.status === 'active' ? '正常' : account.status} /></button>)}{!rows.length && <div className="empty-state"><strong>暂无客户账户</strong><span>点击右上角创建第一个客户账户</span></div>}</div>}
        </Panel>
        <Panel title={current ? current.name + ' · 账户详情' : '创建客户账户'} description="一个客户账户可以绑定多个资金账号">
          <form className="panel-body" onSubmit={create}>
            {!current && <div className="field"><label htmlFor="customer-name">客户账户名称</label><input id="customer-name" value={name} onChange={(e) => setName(e.target.value)} placeholder="例如 星河增强客户账户" /></div>}
            {current ? <><div className="kv"><span>客户账户 ID</span><b>{current.id}</b><span>状态</span><b>{current.status === 'active' ? '正常' : current.status}</b><span>绑定数量</span><b>{current.fundAccountIds.length} 个</b></div><div className="field" style={{ marginTop: 18 }}><label>绑定资金账号（可多选）</label><div className="check-list">{(funds.data || []).map((fund: FundAccount) => <label className="check" key={fund.id}><input type="checkbox" checked={chosen.includes(fund.id)} onChange={() => setChosen((items) => items.includes(fund.id) ? items.filter((id) => id !== fund.id) : items.concat(fund.id))} />{fund.id}<small>{fund.broker} · {fund.productId}</small></label>)}</div></div><div className="inline"><button className="btn btn-primary" type="button" onClick={bind} disabled={busy === 'bind'}>保存绑定</button><button className="btn" type="button" onClick={() => run(current.id, () => adminApi.updateTradingAccount(current.id, { status: current.status === 'active' ? 'disabled' : 'active' }), current.status === 'active' ? '客户账户已停用' : '客户账户已启用')}>{current.status === 'active' ? '停用账户' : '启用账户'}</button><button className="btn btn-danger" type="button" onClick={() => { if (window.confirm('确认删除客户账户 ' + current.id + '？')) void run(current.id, () => adminApi.deleteTradingAccount(current.id), '客户账户已删除'); }}>删除客户账户</button></div></> : <><p className="empty">还没有客户账户，请先填写名称。</p><button className="btn btn-primary" type="submit">创建客户账户</button></>}
          </form>
        </Panel>
      </div>
    </>}
    {section === 'funds' && <>
      {showFund && <form className="panel panel-body inline-form" onSubmit={createFund}><div className="field"><label htmlFor="fund-id">资金账号</label><input id="fund-id" value={fundForm.id} onChange={(e) => setFundForm({ ...fundForm, id: e.target.value })} placeholder="例如 A1002" /></div><div className="field"><label htmlFor="fund-broker">柜台</label><select id="fund-broker" value={fundForm.broker} onChange={(e) => setFundForm({ ...fundForm, broker: e.target.value })}><option>LDP</option><option>CTP</option></select></div><div className="field"><label htmlFor="fund-product">产品 ID</label><input id="fund-product" value={fundForm.productId} onChange={(e) => setFundForm({ ...fundForm, productId: e.target.value })} /></div><button className="btn btn-primary" type="submit" disabled={busy === 'fund'}>保存资金账号</button></form>}
      <Panel title="资金账号列表" description={(funds.data?.length || 0) + ' 个资金账号，可被多个客户账户绑定'}>
        <Loading loading={funds.loading} error={funds.error} retry={funds.reload} />
        {funds.data && (funds.data.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>资金账号</th><th>产品</th><th>柜台</th><th>通道</th><th>权限</th></tr></thead><tbody>{funds.data.map((fund) => <tr key={fund.id}><td><strong>{fund.id}</strong></td><td>{fund.productId}</td><td>{fund.broker}</td><td><Badge value={fund.status === 'ok' ? '正常' : fund.status} /></td><td className="muted">{fund.permissions.join(' + ')}</td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无资金账号</strong><span>点击右上角新建资金账号</span></div>)}
      </Panel>
    </>}
  </>;
}
function ConfigurationServices({ section }: { section: ConfigSection }) {
  const settings = useRemote(() => adminApi.settings(), 'config-settings');
  const dispatches = useRemote(() => adminApi.dispatches(), 'config-dispatches');
  const services = useRemote(() => adminApi.services(), 'config-services');
  const [form, setForm] = useState({ marketSource: '', pushLagLineMs: '', tradeDay: '' });
  const [busy, setBusy] = useState('');
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  useEffect(() => {
    if (!settings.data) return;
    setForm({ marketSource: settings.data.marketSource || '', pushLagLineMs: String(settings.data.pushLagLineMs ?? ''), tradeDay: settings.data.tradeDay || '' });
  }, [settings.data]);
  const refresh = () => { settings.reload(); dispatches.reload(); services.reload(); };
  const run = async (key: string, work: () => Promise<unknown>, msg: string) => {
    setBusy(key); setError(''); setNotice('');
    try { await work(); setNotice(msg); refresh(); }
    catch (e) { setError(e instanceof Error ? e.message : '操作失败'); }
    finally { setBusy(''); }
  };
  const saveSettings = async (e: FormEvent) => {
    e.preventDefault();
    if (!form.marketSource.trim() || !form.tradeDay.trim()) { setError('请填写行情源和交易日'); return; }
    const lag = Number(form.pushLagLineMs);
    if (!Number.isFinite(lag) || lag < 0) { setError('推送延迟阈值必须是非负数字'); return; }
    await run('settings', () => adminApi.updateSettings({ marketSource: form.marketSource.trim(), pushLagLineMs: lag, tradeDay: form.tradeDay.trim() }), '系统参数已保存');
  };
  const sectionInfo = section === 'settings'
    ? { eyebrow: 'CONFIGURATION', title: '系统参数', description: '维护行情源、推送延迟阈值和当前交易日，变更会写入操作审计。' }
    : section === 'dispatches'
      ? { eyebrow: 'CONFIGURATION', title: '配置下发', description: '查看配置版本下发记录，失败或异常时可以重试下发。' }
      : { eyebrow: 'SERVICE CONTROL', title: '服务状态', description: '查看管理端控制面服务和后台 worker 的运行状态。' };
  const sectionLoading = section === 'settings' ? settings.loading : section === 'dispatches' ? dispatches.loading : services.loading;
  const sectionError = section === 'settings' ? settings.error : section === 'dispatches' ? dispatches.error : services.error;
  return <>
    <Head eyebrow={sectionInfo.eyebrow} title={sectionInfo.title} description={sectionInfo.description} refresh={refresh} loading={sectionLoading} />
    <Feedback error={error || sectionError} notice={notice} />
    {section === 'settings' && <div className="split config-settings-layout">
      <Panel title="系统参数" description="修改后立即保存并记录审计">
        <form className="panel-body" onSubmit={saveSettings}>
          <div className="field"><label htmlFor="config-market-source">主行情源</label><input id="config-market-source" value={form.marketSource} onChange={(e) => setForm({ ...form, marketSource: e.target.value })} placeholder="例如 主行情源" /></div>
          <div className="field"><label htmlFor="config-push-lag">推送延迟阈值（毫秒）</label><input id="config-push-lag" type="number" min="0" step="1" value={form.pushLagLineMs} onChange={(e) => setForm({ ...form, pushLagLineMs: e.target.value })} placeholder="300" /></div>
          <div className="field"><label htmlFor="config-trade-day">当前交易日</label><input id="config-trade-day" type="date" value={form.tradeDay} onChange={(e) => setForm({ ...form, tradeDay: e.target.value })} /></div>
          <button className="btn btn-primary" type="submit" disabled={busy === 'settings'}>{busy === 'settings' ? '保存中…' : '保存系统参数'}</button>
        </form>
      </Panel>
      <Panel title="交易日历" description="由配置服务提供的近期日历">
        <div className="panel-body config-calendar">{settings.data?.calendar?.length ? settings.data.calendar.map((item) => <div className="config-calendar-row" key={item.date}><span>{item.date}</span><Badge value={item.kind} /></div>) : <div className="empty-state"><strong>暂无交易日历</strong><span>配置服务尚未返回日历数据</span></div>}</div>
      </Panel>
    </div>}
    {section === 'dispatches' && <Panel title="配置下发记录" description={(dispatches.data?.length || 0) + ' 条最近下发记录'}>
      <Loading loading={dispatches.loading} error={dispatches.error} retry={dispatches.reload} />
      {dispatches.data && (dispatches.data.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>版本</th><th>类型</th><th>目标服务</th><th>状态</th><th>时间</th><th>操作</th></tr></thead><tbody>{dispatches.data.map((item) => <tr key={item.id}><td><strong>{item.version}</strong><small className="muted">{item.id}</small></td><td>{item.type}</td><td>{item.target}</td><td><Badge value={item.state} /></td><td className="muted">{time(item.time)}</td><td><button className="text-button" type="button" disabled={busy === item.id} onClick={() => run(item.id, () => adminApi.retryDispatch(item.id), '配置下发已重试')}>{busy === item.id ? '重试中…' : '重试下发'}</button></td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无配置下发记录</strong><span>配置发布后会在这里留下版本和目标服务记录</span></div>)}
    </Panel>}
    {section === 'services' && <Panel title="配置服务状态" description={(services.data?.length || 0) + ' 个服务'}>
      <Loading loading={services.loading} error={services.error} retry={services.reload} />
      {services.data && (services.data.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>服务</th><th>角色</th><th>状态</th><th>Worker</th><th>运行次数</th><th>最近运行</th><th>最近错误</th></tr></thead><tbody>{services.data.map((item: AdminServiceStatus) => <tr key={item.name}><td><strong>{item.name}</strong></td><td>{item.role || '—'}</td><td><Badge value={item.state || '未知'} /></td><td><Badge value={item.worker?.state || '—'} /></td><td className="num">{item.worker?.runCount ?? '—'}</td><td className="muted">{time(item.worker?.lastRunAt)}</td><td className="muted">{item.worker?.lastError || '—'}</td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无服务状态</strong><span>配置服务状态暂未上报</span></div>)}
    </Panel>}
  </>;
}

function ParentDetail({ detail }: { detail: any }) {
  if (!detail) return <div className="empty-state"><strong>选择一条母单</strong><span>这里会显示执行绩效、子单和成交</span></div>;
  const p = detail.performance;
  return <div className="panel-body"><div className="metrics detail-metrics"><article className="metric"><div className="metric-top"><span>完成率</span><Badge value="正常" /></div><h2 className="num">{Math.round(p.completionRate * 100)}%</h2><div className="metric-foot"><span>{p.filledQty.toLocaleString()} / {p.targetQty.toLocaleString()}</span></div></article><article className="metric"><div className="metric-top"><span>成交均价</span></div><h2 className="num">{p.avgPrice}</h2><div className="metric-foot"><span>基准 {p.benchmarkPrice}</span></div></article><article className="metric"><div className="metric-top"><span>滑点</span></div><h2 className="num">{p.slippageBps} bp</h2><div className="metric-foot"><span>执行绩效</span></div></article></div><div className="kv"><span>执行耗时</span><b>{duration(p.durationMs)}</b><span>子单数量</span><b>{p.childOrderCount}</b><span>成交笔数</span><b>{p.fillCount}</b><span>成交金额</span><b>{p.filledNotional.toLocaleString()}</b></div><h3 className="detail-title">关联子单</h3><div className="table-wrap"><table className="data-table compact"><thead><tr><th>委托</th><th>数量</th><th>均价</th><th>状态</th></tr></thead><tbody>{detail.children.map((order: TradeOrder) => <tr key={order.id}><td>{order.id}</td><td className="num">{order.filledQty} / {order.quantity}</td><td className="num">{order.avgPrice ?? '—'}</td><td><Badge value={order.status} /></td></tr>)}</tbody></table></div><h3 className="detail-title">成交</h3><div className="table-wrap"><table className="data-table compact"><thead><tr><th>成交</th><th>委托</th><th>价格</th><th>数量</th><th>金额</th></tr></thead><tbody>{detail.fills.map((fill: any) => <tr key={fill.id}><td>{fill.id}</td><td>{fill.orderId}</td><td className="num">{fill.price}</td><td className="num">{fill.quantity}</td><td className="num">{fill.amount.toLocaleString()}</td></tr>)}</tbody></table></div></div>;
}
function Trades({ section }: { section: TradeSection }) {
  const parents = useRemote(() => adminApi.tradeParents(), 'trade-parents');
  const orders = useRemote(() => adminApi.tradeOrders(), 'trade-orders');
  const t0 = useRemote(() => adminApi.tradeT0(), 'trade-t0');
  const [selected, setSelected] = useState<TradeParent | null>(null);
  const [detail, setDetail] = useState<any>(null);
  useEffect(() => {
    setSelected(null);
    setDetail(null);
  }, [section]);
  useEffect(() => {
    let active = true;
    if (!selected) { setDetail(null); return () => { active = false; }; }
    adminApi.tradeParent(selected.id).then((value) => active && setDetail(value)).catch(() => active && setDetail(null));
    return () => { active = false; };
  }, [selected?.id]);
  const splitParents = (parents.data?.items || []).filter((item) => item.type === 'split');
  const directOrders = (orders.data?.items || []).filter((order) => !order.parentId);
  const refresh = () => { parents.reload(); orders.reload(); t0.reload(); };
  const sectionInfo = {
    split: { title: '拆单交易详情', description: '查询拆单母单、关联子单、成交明细和执行绩效。', eyebrow: 'SPLIT ORDERS' },
    t0: { title: 'T0 交易详情', description: '查看 T0 实例、母单关联、买卖执行、净敞口和策略收益。', eyebrow: 'T0 TRADING' },
    direct: { title: '普通委托详情', description: '查看未关联母单的直接委托、成交数量和执行状态。', eyebrow: 'DIRECT ORDERS' },
  }[section];
  return <>
    <Head eyebrow={sectionInfo.eyebrow} title={sectionInfo.title} description={sectionInfo.description} refresh={refresh} loading={parents.loading || orders.loading || t0.loading} />
    {section === 'split' && <div className="split trade-detail-layout">
      <Panel title="拆单母单" description={`${splitParents.length} 条拆单母单 · 点击查看子单和绩效`}>
        <Loading loading={parents.loading} error={parents.error} retry={parents.reload} />
        {parents.data && (splitParents.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>母单</th><th>标的</th><th>方向</th><th>目标 / 已成交</th><th>完成率</th><th>状态</th></tr></thead><tbody>{splitParents.map((parent) => <tr key={parent.id} onClick={() => setSelected(parent)} style={{ cursor: 'pointer', background: selected?.id === parent.id ? 'var(--fg-soft)' : undefined }}><td><strong>{parent.name}</strong><small className="muted">{parent.id}</small></td><td>{parent.codeName}<small className="muted">{parent.code}</small></td><td>{parent.side === 'buy' ? '买入' : '卖出'}</td><td className="num">{parent.filledQty.toLocaleString()} / {parent.targetQty.toLocaleString()}</td><td className="num">{Math.round(parent.performance.completionRate * 100)}%</td><td><Badge value={parent.status} /></td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无拆单母单</strong><span>拆单交易产生后会显示在这里</span></div>)}
      </Panel>
      <Panel title={detail ? detail.parent.name + ' · 详情' : '拆单绩效'} description="执行效果、关联子单和成交"><ParentDetail detail={detail} /></Panel>
    </div>}
    {section === 't0' && <Panel title="T0 实例" description={`${t0.data?.total || t0.data?.items.length || 0} 条实例 · 查看敞口和策略收益`}>
      <Loading loading={t0.loading} error={t0.error} retry={t0.reload} />
      {t0.data && (t0.data.items.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>实例</th><th>母单 / 标的</th><th>基础持仓</th><th>买 / 卖</th><th>净敞口</th><th>收益 / PnL</th><th>状态</th><th>更新时间</th></tr></thead><tbody>{t0.data.items.map((item) => <tr key={item.id}><td><strong>{item.id}</strong><small className="muted">{item.accountId}</small></td><td>{item.codeName}<small className="muted">{item.parentId || item.code}</small></td><td className="num">{item.baseQty.toLocaleString()}</td><td className="num">{item.buyQty.toLocaleString()} / {item.sellQty.toLocaleString()}</td><td className="num">{item.netExposure.toLocaleString()}</td><td className="num">{item.returnBps} bp · {item.pnl.toLocaleString()}</td><td><Badge value={item.status} /></td><td className="muted">{time(item.updatedAt)}</td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无 T0 实例</strong><span>T0 运行后会显示敞口和收益数据</span></div>)}
    </Panel>}
    {section === 'direct' && <Panel title="普通委托" description={`${directOrders.length} 条直接委托 · 未关联母单的交易请求`}>
      <Loading loading={orders.loading} error={orders.error} retry={orders.reload} />
      {orders.data && (directOrders.length ? <div className="table-wrap"><table className="data-table"><thead><tr><th>委托</th><th>资金账户</th><th>标的</th><th>方向 / 数量</th><th>价格</th><th>状态</th><th>时间</th></tr></thead><tbody>{directOrders.map((order) => <tr key={order.id}><td><strong>{order.id}</strong><small className="muted">{order.type}</small></td><td className="num">{order.fundAccountId}</td><td>{order.codeName}<small className="muted">{order.code}</small></td><td>{order.side === 'buy' ? '买入' : '卖出'} · <span className="num">{order.filledQty.toLocaleString()} / {order.quantity.toLocaleString()}</span></td><td className="num">{order.avgPrice ?? order.price ?? '—'}</td><td><Badge value={order.status} /></td><td className="muted">{time(order.createdAt)}</td></tr>)}</tbody></table></div> : <div className="empty-state"><strong>暂无普通委托</strong><span>未关联母单的直接委托会显示在这里</span></div>)}
    </Panel>}
  </>;
}

type OpsSection = 'monitor' | 'chat';

function Ops({ section }: { section: OpsSection }) {
  const incidents = useRemote(() => adminApi.incidents(), 'ops-incidents');
  const checks = useRemote(() => adminApi.checkRuns(), 'ops-checks');
  const agent = useRemote(() => adminApi.agent(), 'ops-agent');
  const messages = useRemote(() => adminApi.opsMessages(), 'ops-messages');
  const [selected, setSelected] = useState<OpsIncident | null>(null);
  const [detail, setDetail] = useState<{ incident: OpsIncident; timeline: OpsTimelineItem[]; diagnoses: OpsDiagnosis[] } | null>(null);
  const [text, setText] = useState('');
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const [streamingText, setStreamingText] = useState('');
  const [streamingSessionId, setStreamingSessionId] = useState('');
  const [chatMode, setChatMode] = useState<'chat' | 'diagnose'>('chat');
  const [sidebarCollapsed, setSidebarCollapsed] = useState(false);
  const [sessions, setSessions] = useState<OpsChatSession[]>(readOpsChatSessions);
  const [sessionQuery, setSessionQuery] = useState('');
  const [activeSessionId, setActiveSessionId] = useState(() => readOpsChatSessions()[0]?.id || '');
  const chatListRef = useRef<HTMLDivElement>(null);
  const textAreaRef = useRef<HTMLTextAreaElement>(null);
  const streamAbortRef = useRef<AbortController | null>(null);
  const streamCancelledRef = useRef(false);
  const importedServerMessages = useRef(false);
  const rows = Array.isArray(incidents.data) ? incidents.data : incidents.data?.items || [];

  useEffect(() => {
    let active = true;
    if (!selected) { setDetail(null); return () => { active = false; }; }
    Promise.all([adminApi.incident(selected.id), adminApi.incidentTimeline(selected.id), adminApi.incidentDiagnoses(selected.id)])
      .then(([incident, timeline, diagnoses]) => active && setDetail({ incident, timeline, diagnoses }))
      .catch(() => active && setDetail(null));
    return () => { active = false; };
  }, [selected?.id]);

  useEffect(() => {
    if (!sessions.length) {
      const session = newOpsChatSession();
      setSessions([session]);
      setActiveSessionId(session.id);
    }
  }, [sessions.length]);

  useEffect(() => {
    window.localStorage.setItem(opsChatStorageKey(), JSON.stringify(sessions));
  }, [sessions]);

  useEffect(() => {
    if (importedServerMessages.current || !messages.data) return;
    importedServerMessages.current = true;
    const serverMessages = messages.data.items.slice().reverse();
    if (!serverMessages.length) return;
    setSessions((current) => {
      if (current.length !== 1 || current[0].messages.length) return current;
      const session = current[0];
      return [{ ...session, title: chatTitle(serverMessages[0].text), messages: serverMessages, updatedAt: serverMessages.at(-1)?.createdAt || session.updatedAt }];
    });
  }, [messages.data]);

  const activeSession = sessions.find((session) => session.id === activeSessionId) || sessions[0];
  const activeMessages = activeSession?.messages || [];
  const visibleSessions = sessions.filter((session) => !sessionQuery.trim() || session.title.toLowerCase().includes(sessionQuery.trim().toLowerCase()));
  const latestAgentMessage = [...activeMessages].reverse().find((message) => message.direction === 'from-agent');
  const chatHeaderMeta = notice || (latestAgentMessage ? latestAgentMessage.state === 'unavailable' ? 'Agent 未连接' : latestAgentMessage.state === 'degraded' ? 'Agent 诊断暂不可用' : `Agent 已回复${latestAgentMessage.modelName ? `（${latestAgentMessage.modelName}）` : ''}` : '');

  useEffect(() => {
    if (!activeSessionId && activeSession) setActiveSessionId(activeSession.id);
  }, [activeSessionId, activeSession]);

  useEffect(() => {
    const list = chatListRef.current;
    if (list) list.scrollTop = list.scrollHeight;
  }, [activeSessionId, activeMessages.length, streamingText, busy]);

  const updateSession = (id: string, update: (session: OpsChatSession) => OpsChatSession) => {
    setSessions((current) => current.map((session) => session.id === id ? update(session) : session));
  };

  const startConversation = () => {
    const session = newOpsChatSession();
    setSessions((current) => [session, ...current].slice(0, 30));
    setActiveSessionId(session.id);
    setText('');
    setError('');
    setNotice('');
    window.setTimeout(() => textAreaRef.current?.focus(), 0);
  };

  const removeConversation = (id: string) => {
    if (sessions.length <= 1) {
      updateSession(id, (session) => ({ ...session, title: '新对话', updatedAt: new Date().toISOString(), messages: [] }));
      setText('');
      return;
    }
    const remaining = sessions.filter((session) => session.id !== id);
    setSessions(remaining);
    if (id === activeSessionId) setActiveSessionId(remaining[0].id);
    setText('');
  };

  const stopStream = () => {
    if (!busy || !streamAbortRef.current) return;
    streamCancelledRef.current = true;
    streamAbortRef.current.abort();
  };

  const send = async (e: FormEvent) => {
    e.preventDefault();
    const prompt = text.trim();
    if (!prompt || busy || !activeSession) return;
    const sessionId = activeSession.id;
    const now = new Date().toISOString();
    const userMessage: OpsMessage = { id: 'local-' + Date.now(), actor: adminApi.user?.id || 'admin', direction: 'to-agent', text: prompt, createdAt: now, state: 'sent' };
    updateSession(sessionId, (session) => ({
      ...session,
      title: session.title === '新对话' ? chatTitle(prompt) : session.title,
      updatedAt: now,
      messages: [...session.messages, userMessage].slice(-200),
    }));
    setBusy(true);
    setError('');
    setNotice('');
    setStreamingSessionId(sessionId);
    setStreamingText('');
    setText('');
    const streamController = new AbortController();
    streamAbortRef.current = streamController;
    streamCancelledRef.current = false;

    let accumulated = '';
    let finalState = 'acknowledged';
    let model = '';
    let finalReply: OpsMessage | undefined;
    let streamError = '';
    let completed = false;
    try {
      await adminApi.sendOpsMessageStream(prompt, (event) => {
        if (event.type === 'delta') {
          accumulated += String(event.text || '');
          setStreamingText(accumulated);
        }
        if (event.type === 'done' || event.type === 'error') {
          const reply = event.reply as OpsMessage | undefined;
          if (reply) finalReply = reply;
          finalState = reply?.state || (event.type === 'error' ? 'degraded' : 'acknowledged');
          model = reply?.modelName || '';
          if (reply?.text) {
            accumulated = reply.text;
            setStreamingText(reply.text);
          }
          // The backend also sends a readable reply for timeout/unavailable states.
          // Keep transport details such as "timeout" out of the global error banner.
          if (event.type === 'error' && !reply?.text) streamError = 'Agent 暂时无法完成诊断';
        }
      }, streamController.signal);
      completed = true;
      const assistantMessage: OpsMessage = {
        id: finalReply?.id || 'local-reply-' + Date.now(),
        actor: finalReply?.actor || 'ops-agent',
        direction: 'from-agent',
        text: finalReply?.text || accumulated || 'Agent 未返回诊断内容',
        createdAt: finalReply?.createdAt || new Date().toISOString(),
        state: finalReply?.state || finalState,
        modelName: finalReply?.modelName || model,
        actionTaken: finalReply?.actionTaken || false,
      };
      updateSession(sessionId, (session) => ({ ...session, updatedAt: assistantMessage.createdAt, messages: [...session.messages, assistantMessage].slice(-200) }));
      if (streamError) setError(streamError);
      else if (finalState === 'unavailable') setNotice('Agent 当前未连接，消息已记录在本次对话中');
      else if (finalState === 'degraded') setNotice('Agent 暂时无法完成诊断，消息已记录在本次对话中');
      else setNotice('Agent 已回复' + (model ? '（' + model + '）' : ''));
      messages.reload();
    } catch (caught) {
      const aborted = streamCancelledRef.current || (caught instanceof Error && caught.name === 'AbortError');
      if (aborted && !completed) {
        const cancelledMessage: OpsMessage = {
          id: 'local-cancelled-' + Date.now(),
          actor: 'ops-agent',
          direction: 'from-agent',
          text: accumulated || '已停止生成。',
          createdAt: new Date().toISOString(),
          state: 'cancelled',
          actionTaken: false,
        };
        updateSession(sessionId, (session) => ({ ...session, updatedAt: cancelledMessage.createdAt, messages: [...session.messages, cancelledMessage].slice(-200) }));
        setNotice('已停止生成，保留已输出内容');
      } else {
        setError(caught instanceof Error ? caught.message : '消息发送失败');
      }
    } finally {
      if (streamAbortRef.current === streamController) streamAbortRef.current = null;
      setBusy(false);
      setStreamingSessionId('');
      setStreamingText('');
    }
  };

  const sendPreset = (value: string) => {
    setText(value);
    window.setTimeout(() => textAreaRef.current?.focus(), 0);
  };

  const incidentAction = async (id: string, action: 'ack' | 'resolve') => {
    setBusy(true); setError(''); setNotice('');
    try {
      if (action === 'ack') await adminApi.ackIncident(id);
      else await adminApi.resolveIncident(id, '管理端已确认处理');
      setNotice(action === 'ack' ? 'Incident 已认领' : 'Incident 已关闭');
      incidents.reload();
      if (selected?.id === id) setSelected(await adminApi.incident(id));
    } catch (caught) {
      setError(caught instanceof Error ? caught.message : 'Incident 操作失败');
    } finally {
      setBusy(false);
    }
  };

  const refresh = () => { incidents.reload(); checks.reload(); agent.reload(); messages.reload(); };
  const open = rows.filter((item) => !['RESOLVED', 'RECOVERED', 'CLOSED'].includes(String(item.state).toUpperCase())).length;

  return <div className={`ops-view ops-view-${section}`}>
    {section === 'monitor' && <Head eyebrow="OPS CONTROL PLANE" title="OPS 运维监控" description="查看自动化运维 Incident、检查运行和 Agent 诊断，并直接与 Agent 交流。" refresh={refresh} loading={incidents.loading || checks.loading || agent.loading || messages.loading} />}
    <Feedback error={error || incidents.error || checks.error || agent.error || messages.error} />
    <div className={'metrics' + (section === 'chat' ? ' ops-section-hidden' : '')}>
      <article className="metric"><div className="metric-top"><span>未关闭 Incident</span><Badge value={open ? '关注' : '正常'} /></div><h2 className="num">{open}</h2><div className="metric-foot"><span>自动化监控事件</span></div></article>
      <article className="metric"><div className="metric-top"><span>Agent 状态</span><Badge value={agent.data?.stale ? '陈旧' : agent.data?.state || '未知'} /></div><h2>{agent.data?.stale ? '陈旧' : agent.data?.state || '未知'}</h2><div className="metric-foot"><span>{time(agent.data?.lastSeenAt)}</span></div></article>
      <article className="metric"><div className="metric-top"><span>检查运行</span><Badge value="正常" /></div><h2 className="num">{checks.data?.length || 0}</h2><div className="metric-foot"><span>最近检查记录</span></div></article>
      <article className="metric"><div className="metric-top"><span>Agent 消息</span><Badge value="正常" /></div><h2 className="num">{messages.data?.total || 0}</h2><div className="metric-foot"><span>累计对话</span></div></article>
    </div>

    <div className="ops-layout">
      <div className={'ops-chat-workspace' + (section === 'monitor' ? ' ops-section-hidden' : '') + (sidebarCollapsed ? ' is-collapsed' : '')}>
        <aside className={'chat-sidebar' + (sidebarCollapsed ? ' is-collapsed' : '')} aria-label="Agent 对话列表">
          <div className="chat-sidebar-brand"><span className="chat-sidebar-logo">l</span><strong>lumin Agent</strong><button type="button" aria-label={sidebarCollapsed ? '展开对话列表' : '收起对话列表'} title={sidebarCollapsed ? '展开对话列表' : '收起对话列表'} onClick={() => setSidebarCollapsed((value) => !value)}>{sidebarCollapsed ? '›' : '‹'}</button></div>
          <label className="chat-search"><span aria-hidden="true">⌕</span><input aria-label="搜索对话" value={sessionQuery} onChange={(e) => setSessionQuery(e.target.value)} placeholder="搜索对话" /></label>
          <button className="new-chat-button" type="button" onClick={startConversation}><span aria-hidden="true">＋</span>新对话</button>
          <div className="chat-sidebar-label">最近对话</div>
          <div className="chat-session-list">
            {visibleSessions.map((session) => <div className={'chat-session' + (activeSession?.id === session.id ? ' active' : '')} key={session.id}>
              <button type="button" className="chat-session-main" onClick={() => { setActiveSessionId(session.id); setText(''); setNotice(''); }}>
                <span className="chat-session-icon" aria-hidden="true">✦</span>
                <span className="chat-session-copy"><strong>{session.title}</strong><small>{session.messages.length ? session.messages.length + ' 条消息 · ' + chatTime(session.updatedAt) : '暂无消息'}</small></span>
              </button>
              <button type="button" className="chat-session-delete" aria-label={'删除' + session.title} title="删除对话" onClick={() => removeConversation(session.id)}>×</button>
            </div>)}
          </div>
          <div className="chat-sidebar-foot"><span className="dot" />对话保存在本机</div>
        </aside>

        <Panel className="ops-chat-panel" title="OPS Agent" description={activeSession?.title || '新对话'}>
          <div className="chat-topbar"><div className="chat-topbar-brand"><button className="chat-sidebar-toggle" type="button" aria-label={sidebarCollapsed ? '展开对话列表' : '收起对话列表'} title={sidebarCollapsed ? '展开对话列表' : '收起对话列表'} onClick={() => setSidebarCollapsed((value) => !value)}>{sidebarCollapsed ? '›' : '‹'}</button><span className="chat-agent-mark">✦</span><div><strong>OPS Agent</strong><small>{activeSession?.title || '新对话'}{chatHeaderMeta ? ` · ${chatHeaderMeta}` : ''}</small></div></div><div className="chat-panel-actions"><span className="chat-live"><i className="dot" />在线</span><button className="text-button" type="button" onClick={refresh} disabled={incidents.loading || checks.loading || agent.loading || messages.loading}>刷新</button><button className="text-button" type="button" onClick={() => activeSession && removeConversation(activeSession.id)} disabled={busy || !activeSession?.messages.length}>清空</button><button className="text-button" type="button" onClick={startConversation}>新对话</button></div></div>
          <div className={'chat-mode-switch' + (!activeMessages.length && !busy ? ' is-landing' : '')}><button className={'chat-mode' + (chatMode === 'chat' ? ' active' : '')} type="button" onClick={() => setChatMode('chat')}>对话</button><button className={'chat-mode' + (chatMode === 'diagnose' ? ' active' : '')} type="button" onClick={() => { setChatMode('diagnose'); sendPreset('请从监控视角梳理当前服务状态、异常和建议检查项。'); }}>诊断</button></div>
          <div className={'chat-toolbar' + (!activeMessages.length && !busy ? ' chat-toolbar-hidden' : '')}><button className="text-button" type="button" onClick={() => sendPreset('报告当前 Agent 状态、数据源状态和最近一次检查。')}>查询状态</button><button className="text-button" type="button" onClick={() => sendPreset('检查最近 5 分钟的监控健康情况，并列出需要人工确认的异常。')}>检查最近健康度</button><button className="text-button" type="button" onClick={() => sendPreset('解释当前未关闭 Incident 的可能原因和建议检查项。')}>诊断 Incident</button></div>
          <div className="chat-list" ref={chatListRef}>
            {activeMessages.map((message) => <div className={'chat-message ' + (message.direction === 'to-agent' ? 'mine' : '')} key={message.id}><div><strong>{message.direction === 'to-agent' ? '我' : 'OPS Agent'}</strong><span>{message.modelName ? message.modelName + ' · ' : ''}{time(message.createdAt)}</span></div>{message.direction === 'from-agent' ? <MarkdownContent value={message.text || (message.state === 'streaming' ? 'Agent 正在生成回复…' : 'Agent 未返回诊断内容')} /> : <p>{message.text}</p>}{message.state === 'unavailable' && <small className="chat-state">Agent 未连接</small>}{message.state === 'degraded' && <small className="chat-state">诊断暂不可用</small>}{message.state === 'cancelled' && <small className="chat-state">已停止生成，以上为已输出内容</small>}</div>)}
            {busy && streamingSessionId === activeSession?.id && <div className="chat-message streaming-message"><div><strong>OPS Agent</strong><span>实时输出</span></div><MarkdownContent value={streamingText || 'Agent 正在分析…'} /><small className="chat-state">流式诊断中</small></div>}
            {!activeMessages.length && !busy && <div className="chat-landing"><h2>有什么我能帮你的吗？</h2><p>描述服务、时间范围或异常现象，Agent 会给出只读分析。</p><div className="landing-suggestions"><button type="button" onClick={() => sendPreset('报告当前 Agent 状态、数据源状态和最近一次检查。')}>查询当前 Agent 状态</button><button type="button" onClick={() => sendPreset('检查最近 5 分钟的监控健康情况，并列出需要人工确认的异常。')}>检查最近健康度</button><button type="button" onClick={() => sendPreset('解释当前未关闭 Incident 的可能原因和建议检查项。')}>诊断未关闭 Incident</button></div></div>}
          </div>
          <form className="chat-form" onSubmit={send}><textarea ref={textAreaRef} aria-label="发送给 Agent 的调试消息" value={text} onChange={(e) => setText(e.target.value)} onKeyDown={(e) => { if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); e.currentTarget.form?.requestSubmit(); } }} rows={3} placeholder="发消息或按空格说话…" /><div className="chat-composer-footer"><div className="chat-tools"><button className="chat-tool" type="button" aria-label="添加上下文">＋</button><button className="chat-tool chat-tool-label" type="button" onClick={() => sendPreset('请基于当前监控上下文给出只读诊断。')}>监控上下文</button><span className="chat-hint">Ctrl/⌘ + Enter 发送</span></div>{busy ? <button className="chat-send chat-stop" type="button" aria-label="停止生成" title="停止生成" onClick={stopStream}>■</button> : <button className="chat-send" type="submit" aria-label="发送给 Agent" disabled={!text.trim() || !activeSession}>↑</button>}</div></form>
        </Panel>
      </div>

      <div className={'ops-support stack' + (section === 'chat' ? ' ops-section-hidden' : '')}>
        <Panel title="Incident 列表" description={rows.length + ' 条运行事件'}><Loading loading={incidents.loading} error={incidents.error} retry={incidents.reload} />{incidents.data && (rows.length ? <div className="alert-list">{rows.map((incident) => <div className="alert" key={incident.id}><i className={'alert-bar ' + (incident.state === 'OPEN' ? 'danger' : 'warn')} /><div><strong>{incident.title || incident.summary || '运行 Incident'}</strong><p>{incident.detail || incident.service || '自动化监控事件'}</p><div className="alert-actions"><Badge value={incident.state || 'OPEN'} /><button className="text-button" type="button" onClick={() => setSelected(incident)}>查看诊断</button>{String(incident.state).toUpperCase() === 'OPEN' && <button className="text-button" type="button" disabled={busy} onClick={() => incidentAction(incident.id, 'ack')}>认领</button>}{!['RESOLVED', 'RECOVERED', 'CLOSED'].includes(String(incident.state).toUpperCase()) && <button className="text-button danger-text" type="button" disabled={busy} onClick={() => incidentAction(incident.id, 'resolve')}>关闭</button>}</div></div><time>{time(incident.lastSeenAt || incident.occurredAt)}</time></div>)}</div> : <div className="ops-empty"><strong>暂无未关闭 Incident</strong><span>自动化监控事件会在这里显示</span></div>)}</Panel>
        <Panel title="最近检查运行" description="由 ops-monitor-agent 上报"><Loading loading={checks.loading} error={checks.error} retry={checks.reload} />{checks.data && (checks.data.length ? <div className="table-wrap"><table className="data-table compact"><thead><tr><th>检查</th><th>目标</th><th>状态</th><th>结束时间</th></tr></thead><tbody>{checks.data.slice(0, 8).map((check) => <tr key={check.id}><td>{check.checkId}</td><td>{check.target || '—'}</td><td><Badge value={check.state || check.result || '未知'} /></td><td className="muted">{time(check.completedAt || check.startedAt)}</td></tr>)}</tbody></table></div> : <div className="ops-empty"><strong>暂无检查运行记录</strong><span>收到 ops-monitor-agent 上报后会显示在这里</span></div>)}</Panel>
      </div>
    </div>

    {detail && <div className="drawer-backdrop open" role="presentation" onClick={() => setSelected(null)}><aside className="drawer open" role="dialog" aria-modal="true" onClick={(e) => e.stopPropagation()}><div className="drawer-head"><div><h2>{detail.incident.title || 'Incident 详情'}</h2><p>{detail.incident.id}</p></div><button className="text-button" type="button" onClick={() => setSelected(null)}>关闭</button></div><div className="drawer-body"><div className="kv"><span>状态</span><b>{detail.incident.state}</b><span>服务</span><b>{detail.incident.service || '—'}</b><span>严重度</span><b>{detail.incident.severity || '—'}</b></div>{(detail.diagnoses[0] || detail.incident.currentDiagnosis) && <div className="diagnosis-box"><strong>{(detail.diagnoses[0] || detail.incident.currentDiagnosis)?.summary || 'Agent 暂无结论'}</strong></div>}<h3 className="detail-title">证据时间线</h3>{detail.timeline.map((item) => <div className="event" key={item.id}><time>{time(item.time)}</time><p><strong>{item.title || item.type || '运行事件'}</strong><br />{item.detail || '—'}</p></div>)}</div></aside></div>}
  </div>;
}

export default function App() {
  const [view, setView] = useState<View>('management'); const [customerSection, setCustomerSection] = useState<CustomerSection>('customers'); const [tradeSection, setTradeSection] = useState<TradeSection>('split'); const [configSection, setConfigSection] = useState<ConfigSection>('settings'); const [opsSection, setOpsSection] = useState<OpsSection>('monitor'); const [sidebarCollapsed, setSidebarCollapsed] = useState(() => window.localStorage.getItem('lumin-admin-sidebar-collapsed') === '1'); const [authenticated, setAuthenticated] = useState(Boolean(adminApi.token)); const [mustChangePassword, setMustChangePassword] = useState(Boolean(adminApi.user?.mustChangePassword)); const [notice, setNotice] = useState(''); const [service, setService] = useState<'online' | 'offline'>('offline'); const [loading, setLoading] = useState(false);
  useEffect(() => { window.localStorage.setItem('lumin-admin-sidebar-collapsed', sidebarCollapsed ? '1' : '0'); }, [sidebarCollapsed]);
  useEffect(() => {
    const expire = () => { setAuthenticated(false); setMustChangePassword(false); setNotice('登录已失效，请重新登录'); };
    window.addEventListener('lumin-admin-session-expired', expire);
    return () => window.removeEventListener('lumin-admin-session-expired', expire);
  }, []);
  useEffect(() => { if (!authenticated || mustChangePassword) return; setLoading(true); adminApi.overview().then(() => setService('online')).catch((e: unknown) => { const apiError = e as AdminApiError; if (apiError.code === 40101 || apiError.status === 401) { adminApi.clearLocalSession(); setAuthenticated(false); setMustChangePassword(false); setNotice('登录已失效，请重新登录'); } else if (apiError.code === 42801) { setMustChangePassword(true); setService('online'); } else setService('offline'); }).finally(() => setLoading(false)); }, [authenticated, mustChangePassword]);
  const logout = async () => { try { await adminApi.logout(); } catch { adminApi.clearLocalSession(); } setAuthenticated(false); setMustChangePassword(false); setNotice('已退出登录'); };
  if (!authenticated) return <LoginPage onSuccess={(user) => { setAuthenticated(true); setMustChangePassword(Boolean(user.mustChangePassword)); setNotice(''); setView('management'); }} notice={notice} />;
  if (mustChangePassword) return <ChangePasswordPage onSuccess={() => { setMustChangePassword(false); setNotice('密码已修改'); }} onLogout={async () => { try { await adminApi.logout(); } catch { /* local cleanup still prevents a stale browser session */ } adminApi.clearLocalSession(); setAuthenticated(false); setMustChangePassword(false); }} />;
  const current = nav.find((item) => item.id === view) || nav[0];
  const currentLabel = view === 'trading-accounts'
    ? current.label + ' / ' + (customerSections.find((item) => item.id === customerSection)?.label || '客户账户')
    : view === 'trades'
      ? current.label + ' / ' + (tradeSections.find((item) => item.id === tradeSection)?.label || '拆单交易')
      : view === 'config'
        ? current.label + ' / ' + (configSections.find((item) => item.id === configSection)?.label || '系统参数')
        : view === 'ops'
          ? current.label + ' / ' + (opsSection === 'monitor' ? '监控面板' : 'Agent 对话')
          : current.label;
  return (
    <div className={'shell' + (sidebarCollapsed ? ' is-sidebar-collapsed' : '')}>
      <aside className="sidebar">
        <div className="brand">
          <span className="brand-mark">l</span>
          <div className="brand-copy"><strong>lumin</strong><small>运维管理后台 · 9991</small></div>
          <button className="sidebar-toggle" type="button" aria-label={sidebarCollapsed ? '展开菜单' : '折叠菜单'} title={sidebarCollapsed ? '展开菜单' : '折叠菜单'} onClick={() => setSidebarCollapsed((value) => !value)}>{sidebarCollapsed ? '›' : '‹'}</button>
        </div>
        <div className="sidebar-intro">管理端功能</div>
        <nav aria-label="管理端主导航">
          <div className="nav-group">
            {nav.map((item) => {
              const expandable = item.id === 'trading-accounts' || item.id === 'trades' || item.id === 'config' || item.id === 'ops';
              const expanded = view === item.id;
              return <div className="nav-entry" key={item.id}>
                <button className={'nav-item' + (expanded ? ' active' : '')} type="button" title={item.label} onClick={() => { setView(item.id); if (expandable && sidebarCollapsed) setSidebarCollapsed(false); }}>
                  <span aria-hidden="true" style={{ width: 16, textAlign: 'center' }}>{item.icon}</span>
                  <span>{item.label}</span>
                  {expandable && <span className="nav-chevron" aria-hidden="true">{expanded ? '⌃' : '⌄'}</span>}
                </button>
                {item.id === 'trading-accounts' && expanded && <div className="nav-subgroup" role="group" aria-label="客户管理端子菜单">
                  {customerSections.map((sub) => <button className={'nav-subitem' + (customerSection === sub.id ? ' active' : '')} type="button" key={sub.id} onClick={() => { setView('trading-accounts'); setCustomerSection(sub.id); }}><span className="nav-subdot" />{sub.label}</button>)}
                </div>}
                {item.id === 'trades' && expanded && <div className="nav-subgroup" role="group" aria-label="交易管理子菜单">
                  {tradeSections.map((sub) => <button className={'nav-subitem' + (tradeSection === sub.id ? ' active' : '')} type="button" key={sub.id} onClick={() => { setView('trades'); setTradeSection(sub.id); }}><span className="nav-subdot" />{sub.label}</button>)}
                </div>}
                {item.id === 'config' && expanded && <div className="nav-subgroup" role="group" aria-label="配置服务管理子菜单">
                  {configSections.map((sub) => <button className={'nav-subitem' + (configSection === sub.id ? ' active' : '')} type="button" key={sub.id} onClick={() => { setView('config'); setConfigSection(sub.id); }}><span className="nav-subdot" />{sub.label}</button>)}
                </div>}
                {item.id === 'ops' && expanded && <div className="nav-subgroup" role="group" aria-label="OPS 运维监控子菜单">
                  <button className={'nav-subitem' + (opsSection === 'monitor' ? ' active' : '')} type="button" onClick={() => { setView('ops'); setOpsSection('monitor'); }}><span className="nav-subdot" />监控面板</button>
                  <button className={'nav-subitem' + (opsSection === 'chat' ? ' active' : '')} type="button" onClick={() => { setView('ops'); setOpsSection('chat'); }}><span className="nav-subdot" />Agent 对话</button>
                </div>}
              </div>;
            })}
          </div>
        </nav>
        <div className="sidebar-foot">9991 管理端 · 9990 交易端独立运行<code>admin.lumin.internal</code></div>
      </aside>
      <main className="main">
        <header className="topbar">
          <div className="crumbs">运维管理后台 <span style={{ margin: '0 8px', color: 'var(--border)' }}>/</span> <strong>{currentLabel}</strong></div>
          <select className="mobile-nav" aria-label="切换管理端功能" value={view} onChange={(e) => setView(e.target.value as View)}>{nav.map((item) => <option key={item.id} value={item.id}>{item.label}</option>)}</select>
          <div className="top-actions"><span className={'security-badge ' + (service === 'offline' ? 'is-offline' : '')}><i className="dot pulse" />{loading ? '连接中…' : service === 'online' ? '服务已连接' : '服务离线'}</span><div className="user-menu"><div className="avatar">{(adminApi.user?.id || 'admin').slice(0, 2).toUpperCase()}</div><div className="who"><strong>{adminApi.user?.id || 'admin'}</strong><span className="user-caption">管理账号</span></div><button className="logout-button" type="button" onClick={logout}>退出</button></div></div>
        </header>
        <div className="content">{view === 'management' && <ManagementAccounts />}{view === 'trading-accounts' && <TradingAccounts section={customerSection} />}{view === 'trades' && <Trades section={tradeSection} />}{view === 'config' && <ConfigurationServices section={configSection} />}{view === 'ops' && <Ops section={opsSection} />}</div>
      </main>
    </div>
  );
}
