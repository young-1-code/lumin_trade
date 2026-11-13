import { Button, Form, Select, Switch } from 'antd';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import { quoteStore } from '../stores/quoteStore';
import type { BizType } from '../shared/types';

interface SettingsValues {
  defaultBiz: BizType;
  quoteFlushMs: number;
  confirmOrder: boolean;
  soundEnabled: boolean;
}

const BIZ_OPTIONS: { value: BizType; label: string }[] = [
  { value: 'spot', label: '现货' },
  { value: 'margin', label: '两融' },
  { value: 'future', label: '期货' },
];

const FLUSH_OPTIONS = [100, 200, 500].map((value) => ({
  value,
  label: `${value}ms`,
}));

export default function SettingsPage() {
  const prefs = useUiStore((state) => state.prefs);
  const setPrefs = useUiStore((state) => state.setPrefs);
  const setBiz = useSessionStore((state) => state.setBiz);

  const onFinish = (values: SettingsValues) => {
    setPrefs(values);
    setBiz(values.defaultBiz);
    quoteStore.setFlushMs(values.quoteFlushMs);
  };

  return (
    <div className="page settings-page">
      <div className="page-heading compact-page-heading">
        <div>
          <div className="page-eyebrow">终端偏好 / PREFERENCES</div>
          <h1>设置</h1>
          <p>调整交易习惯、告警反馈和快捷操作。</p>
        </div>
      </div>
      <div className="settings-layout">
        <section className="settings-card">
          <div className="section-heading">
            <span className="section-kicker">WORKSPACE</span>
            <h2>工作台偏好</h2>
          </div>
          <Form<SettingsValues>
            layout="vertical"
            initialValues={prefs}
            onFinish={onFinish}
          >
            <Form.Item label="默认业务" name="defaultBiz">
              <Select options={BIZ_OPTIONS} />
            </Form.Item>
            <Form.Item label="行情刷新频率" name="quoteFlushMs">
              <Select options={FLUSH_OPTIONS} />
            </Form.Item>
            <Form.Item label="下单二次确认" name="confirmOrder" valuePropName="checked">
              <Switch aria-label="下单二次确认" />
            </Form.Item>
            <Form.Item label="风控告警声音" name="soundEnabled" valuePropName="checked">
              <Switch aria-label="风控告警声音" />
            </Form.Item>
            <Form.Item>
              <Button type="primary" htmlType="submit">
                保存设置
              </Button>
            </Form.Item>
          </Form>
        </section>
        <section className="settings-card shortcut-card">
          <div className="section-heading">
            <span className="section-kicker">SHORTCUTS</span>
            <h2>快捷键</h2>
          </div>
          <ul className="shortcut-list" data-testid="shortcut-list">
            <li><kbd>❶</kbd> 买入</li>
            <li><kbd>❷</kbd> 卖出</li>
            <li><kbd>Enter</kbd> 确认委托弹层</li>
          </ul>
        </section>
      </div>
    </div>
  );
}
