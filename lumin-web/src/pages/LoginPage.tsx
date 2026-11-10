import { useState } from 'react';
import { Alert, Button, Card, Form, Input } from 'antd';
import { useNavigate } from 'react-router-dom';
import { api } from '../api';
import { ApiError } from '../api/client';
import { describeError } from '../shared/errors';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';

interface LoginForm {
  username: string;
  password: string;
  totp: string;
}

export default function LoginPage() {
  const navigate = useNavigate();
  const login = useSessionStore((state) => state.login);
  const [error, setError] = useState<string | null>(null);
  const [loading, setLoading] = useState(false);

  const onFinish = async (values: LoginForm) => {
    setLoading(true);
    setError(null);
    try {
      const result = await api.login(values);
      login(result);
      // 登录时应用设置页保存的默认业务，否则 logout 重置的 spot 会覆盖偏好。
      useSessionStore.getState().setBiz(useUiStore.getState().prefs.defaultBiz);
      navigate('/order', { replace: true });
    } catch (caught) {
      if (caught instanceof ApiError) {
        const described = describeError(caught.code, caught.message);
        setError(`${described.title}：${described.detail}`);
      } else {
        setError('登录失败，请稍后重试');
      }
    } finally {
      setLoading(false);
    }
  };

  return (
    <main className="login-page">
      <Card className="login-card">
        <h1>登录 lumin 交易终端</h1>
        <p className="login-subtitle">账号密码 + 动态验证码双因素认证</p>
        {error && <Alert type="error" showIcon message={error} />}
        <Form<LoginForm> layout="vertical" onFinish={onFinish} requiredMark={false}>
          <Form.Item
            label="账号"
            name="username"
            rules={[{ required: true, message: '请输入账号' }]}
          >
            <Input autoComplete="username" placeholder="请输入账号" />
          </Form.Item>
          <Form.Item
            label="密码"
            name="password"
            rules={[{ required: true, message: '请输入密码' }]}
          >
            <Input.Password autoComplete="current-password" placeholder="请输入密码" />
          </Form.Item>
          <Form.Item
            label="动态验证码"
            name="totp"
            rules={[
              { required: true, message: '请输入动态验证码' },
              { pattern: /^\d{6}$/, message: '动态验证码为 6 位数字' },
            ]}
          >
            <Input maxLength={6} placeholder="6 位动态验证码" />
          </Form.Item>
          <Button type="primary" htmlType="submit" block loading={loading}>
            登录
          </Button>
        </Form>
      </Card>
    </main>
  );
}
