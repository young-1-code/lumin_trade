import { Button, Form, Select, Switch } from 'antd';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import { quoteStore } from '../stores/quoteStore';
import type { BizType } from '../shared/types';

interface SettingsValues {
  defaultBiz: BizType;
  quoteFlushMs: number;
  confirmOrder: boolean;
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
      <h2>设置</h2>
      <Form<SettingsValues>
        layout="vertical"
        initialValues={prefs}
        onFinish={onFinish}
        style={{ maxWidth: 420 }}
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
        <Form.Item>
          <Button type="primary" htmlType="submit">
            保存
          </Button>
        </Form.Item>
      </Form>
    </div>
  );
}
