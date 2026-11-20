import { useState, type FormEvent } from 'react';
import { adminApi, type AdminUser } from '../api/admin';

type LoginPageProps = {
  onSuccess: (user: AdminUser) => void;
  notice?: string;
};

export default function LoginPage({ onSuccess, notice }: LoginPageProps) {
  const [username, setUsername] = useState('');
  const [password, setPassword] = useState('');
  const [showPassword, setShowPassword] = useState(false);
  const [totp, setTotp] = useState('');
  const [error, setError] = useState('');
  const [loading, setLoading] = useState(false);

  const submit = async (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    if (!username.trim() || !password || !/^\d{6}$/.test(totp)) {
      setError('请输入账号、密码和 6 位动态验证码');
      return;
    }
    setLoading(true);
    setError('');
    try {
      const user = await adminApi.login(username.trim(), password, totp);
      onSuccess(user);
    } catch (caught) {
      const message = caught instanceof TypeError
        ? '无法连接管理端服务，请确认 admin-backend 已启动'
        : caught instanceof Error ? caught.message : '登录失败，请稍后重试';
      setError(message);
    } finally {
      setLoading(false);
    }
  };

  return <main className="auth-page">
    <div className="auth-aside" aria-hidden="true">
      <div className="auth-grid" />
      <div className="auth-aside-copy"><span className="auth-kicker">LUMIN CONTROL PLANE</span><h2>让每一次<br /><em>管控都有依据</em></h2><p>账号、交易、母单和 OPS 监控，在一个安全的内网管理端完成。</p><div className="auth-signal"><i className="dot" /> 内网服务 · 运行中</div></div>
    </div>
    <section className="auth-card" aria-labelledby="login-title">
      <div className="auth-brand"><span className="brand-mark">l</span><div><strong>lumin</strong><small>运维管理后台</small></div></div>
      <div className="auth-heading"><span className="eyebrow">SECURE SIGN IN</span><h1 id="login-title">登录管理端</h1><p>使用管理账号继续，9991 为独立运维管理端</p></div>
      {notice && <div className="auth-notice" role="status"><i className="dot" />{notice}</div>}
      {error && <div className="auth-error" role="alert"><i className="dot" />{error}</div>}
      <form className="auth-form" onSubmit={submit}>
        <label htmlFor="auth-username">账号<input id="auth-username" name="username" value={username} onChange={(event) => setUsername(event.target.value)} autoComplete="username" placeholder="输入登录账号" autoFocus /></label>
        <label htmlFor="auth-password">密码<span className="password-input"><input id="auth-password" name="password" type={showPassword ? 'text' : 'password'} value={password} onChange={(event) => setPassword(event.target.value)} autoComplete="current-password" placeholder="输入登录密码" /><button className="password-toggle" type="button" aria-label={showPassword ? '隐藏密码' : '显示密码'} aria-pressed={showPassword} title={showPassword ? '隐藏密码' : '显示密码'} onClick={() => setShowPassword((visible) => !visible)}>{showPassword ? <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M2 12s3.6-8 10-8 10 8 10 8-3.6 8-10 8S2 12 2 12Z" /><circle cx="12" cy="12" r="2.8" /></svg> : <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M3 3l18 18M10.6 10.6a2 2 0 0 0 2.8 2.8M9.9 4.3A10.8 10.8 0 0 1 12 4c5.1 0 8.7 3.5 10 8a10.7 10.7 0 0 1-3.1 5.1M6.2 6.2A10.8 10.8 0 0 0 2 12c1.3 4.5 4.9 8 10 8 1.3 0 2.5-.2 3.6-.7" /></svg>}</button></span></label>
        <label htmlFor="auth-totp">动态验证码<input id="auth-totp" name="totp" inputMode="numeric" pattern="[0-9]*" maxLength={6} value={totp} onChange={(event) => setTotp(event.target.value.replace(/\D/g, '').slice(0, 6))} autoComplete="one-time-code" placeholder="6 位数字" /></label>
        <button className="btn btn-primary auth-submit" type="submit" disabled={loading}>{loading ? <><span className="spin" aria-hidden="true">↻</span>验证中…</> : '登录管理端'}</button>
      </form>
      {import.meta.env.DEV && <div className="auth-dev-hint" role="note"><strong>初始化账号</strong><span>root · 123456 · 动态验证码 000000（首次登录需改密）</span></div>}
      <div className="auth-foot"><span><i className="dot" />内网隔离</span><span>空闲 15 分钟自动锁定</span></div>
    </section>
  </main>;
}
