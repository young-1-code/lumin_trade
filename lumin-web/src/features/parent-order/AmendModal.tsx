import { useEffect } from 'react';
import { Form, Input, InputNumber, Modal } from 'antd';
import { formatQty } from '../../shared/format';
import type { AmendParentRequest, ParentOrder } from '../../shared/types';

interface AmendFormValues {
  remainingQty: number;
  priceLimit?: string;
  timeWindow?: string;
}

export default function AmendModal({
  parent,
  busy,
  onCancel,
  onSubmit,
}: {
  parent: ParentOrder | null;
  busy?: boolean;
  onCancel(): void;
  onSubmit(values: AmendParentRequest): void;
}) {
  const [form] = Form.useForm<AmendFormValues>();

  useEffect(() => {
    if (!parent) {
      return;
    }
    form.setFieldsValue({
      remainingQty: Math.max(1, parent.targetQty - parent.filledQty),
      priceLimit: parent.signalParams['价格上限'] ?? '',
      timeWindow: parent.signalParams['时间窗'] ?? '',
    });
  }, [form, parent]);

  return (
    <Modal
      open={Boolean(parent)}
      title="改单"
      okText="确定"
      cancelText="取消"
      confirmLoading={busy}
      destroyOnHidden
      onCancel={onCancel}
      onOk={() => form.submit()}
    >
      <Form<AmendFormValues>
        form={form}
        layout="vertical"
        onFinish={(values) => {
          onSubmit({
            remainingQty: values.remainingQty,
            priceLimit: values.priceLimit ?? '',
            timeWindow: values.timeWindow,
          });
        }}
      >
        <Form.Item
          label="剩余量"
          name="remainingQty"
          rules={[
            { required: true, message: '请输入剩余量' },
            { type: 'number', min: 1, message: '剩余量必须大于 0' },
          ]}
        >
          <InputNumber min={1} precision={0} style={{ width: '100%' }} />
        </Form.Item>
        <p className="muted">
          已成交 {formatQty(parent?.filledQty ?? 0)} 股，目标量将按已成交 + 剩余量重算。
        </p>
        <Form.Item label="价格约束" name="priceLimit">
          <Input placeholder="留空则不限" />
        </Form.Item>
        <Form.Item label="算法参数：时间窗" name="timeWindow">
          <Input placeholder="如 09:30-14:30" />
        </Form.Item>
      </Form>
    </Modal>
  );
}
