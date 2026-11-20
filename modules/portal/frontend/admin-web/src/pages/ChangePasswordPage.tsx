import { useState, type FormEvent } from 'react';
import { adminApi } from '../api/admin';

type ChangePasswordPageProps = { onSuccess: () => void; onLogout: () => void };

export default function ChangePasswordPage({ onSuccess, onLogout }: ChangePasswordPageProps) {
  const [oldPassword, setOldPassword] = useState('');
  const [newPassword, setNewPassword] = useState('');
  const [confirmPassword, setConfirmPassword] = useState('');
  const [error, setError] = useState('');
  const [loading, setLoading] = useState(false);

  const submit = async (event: FormEvent<HTMLFormElement>) => {
    event.preventDefault();
    if (newPassword.length < 8) { setError('新密码至少 8 位'); return; }
    if (newPassword !== confirmPassword) { setError('两次输入的新密码不一致'); return; }
    setLoading(true); setError('');
    try { await adminApi.changePassword(oldPassword, newPassword); onSuccess(); }
    catch (caught) { setError(caught instanceof Error ? caught.message : '修改密码失败，请稍后重试'); }
    finally { setLoading(false); }
  };

  return <main className="auth-page">
    <div className="auth-aside" aria-hidden="true"><div className="auth-grid" /><div className="auth-aside-copy"><span className="auth-kicker">LUMIN CONTROL PLANE</span><h2>先完成<br /><em>账号安全设置</em></h2><p>首次登录必须修改初始密码，完成后才能进入管理端。</p><div className="auth-signal"><i className="dot" /> 内网服务 · 已登录</div></div></div>
    <section className="auth-card" aria-labelledby="change-password-title">
      <div className="auth-brand"><span className="brand-mark">l</span><div><strong>lumin</strong><small>运维管理后台</small></div></div>
      <div className="auth-heading"><span className="eyebrow">FIRST LOGIN</span><h1 id="change-password-title">修改初始密码</h1><p>为了保护管理端账号，请先设置新的登录密码。</p></div>
      {error && <div className="auth-error" role="alert"><i className="dot" />{error}</div>}
      <form className="auth-form" onSubmit={submit}>
        <label htmlFor="current-password">当前密码<input id="current-password" type="password" value={oldPassword} onChange={(event) => setOldPassword(event.target.value)} autoComplete="current-password" autoFocus /></label>
        <label htmlFor="new-password">新密码<input id="new-password" type="password" value={newPassword} onChange={(event) => setNewPassword(event.target.value)} autoComplete="new-password" placeholder="至少 8 位" /></label>
        <label htmlFor="confirm-password">确认新密码<input id="confirm-password" type="password" value={confirmPassword} onChange={(event) => setConfirmPassword(event.target.value)} autoComplete="new-password" /></label>
        <button className="btn btn-primary auth-submit" type="submit" disabled={loading}>{loading ? '保存中…' : '保存新密码'}</button>
      </form>
      <button className="text-button" type="button" onClick={onLogout}>退出登录</button>
    </section>
  </main>;
}
