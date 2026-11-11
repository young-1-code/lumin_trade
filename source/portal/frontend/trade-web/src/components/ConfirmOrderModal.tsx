import { Descriptions, Modal } from 'antd';
import { BIZ_TEXT, SIDE_TEXT } from '../shared/constants';
import { estimateAmount } from '../shared/fixedpoint';
import { formatMoney, formatPrice, formatQty } from '../shared/format';
import type { OrderType, PlaceOrderRequest } from '../shared/types';

const ORDER_TYPE_TEXT: Record<OrderType, string> = {
  limit: '限价',
  counterparty: '对手方最优',
  queue: '本方最优',
  market: '市价',
};

interface ConfirmOrderModalProps {
  open: boolean;
  request: PlaceOrderRequest | null;
  loading?: boolean;
  onCancel(): void;
  onConfirm(): void;
}

export default function ConfirmOrderModal({
  open,
  request,
  loading = false,
  onCancel,
  onConfirm,
}: ConfirmOrderModalProps) {
  const amount =
    request?.price && request.quantity > 0
      ? estimateAmount(request.price, request.quantity)
      : null;

  return (
    <Modal
      open={open}
      title="确认委托"
      okText="确认"
      cancelText="取消"
      confirmLoading={loading}
      okButtonProps={{ disabled: loading }}
      onOk={onConfirm}
      onCancel={onCancel}
      destroyOnHidden
    >
      <Descriptions column={1} size="small">
        <Descriptions.Item label="代码">
          {request?.code ?? '—'}
        </Descriptions.Item>
        <Descriptions.Item label="业务">
          {request ? BIZ_TEXT[request.bizType] : '—'}
        </Descriptions.Item>
        <Descriptions.Item label="方向">
          {request ? SIDE_TEXT[request.side] : '—'}
        </Descriptions.Item>
        <Descriptions.Item label="类型">
          {request ? ORDER_TYPE_TEXT[request.orderType] : '—'}
        </Descriptions.Item>
        <Descriptions.Item label="价格">
          {request?.price ? formatPrice(request.price) : '市价'}
        </Descriptions.Item>
        <Descriptions.Item label="数量">
          {request ? formatQty(request.quantity) : '—'}
        </Descriptions.Item>
        <Descriptions.Item label="预估金额">
          {amount ? formatMoney(amount) : '市价委托'}
        </Descriptions.Item>
      </Descriptions>
    </Modal>
  );
}
