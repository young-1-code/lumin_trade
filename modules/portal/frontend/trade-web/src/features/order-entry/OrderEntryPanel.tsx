import { useEffect, useRef, useState } from 'react';
import { useMutation, useQueryClient } from '@tanstack/react-query';
import {
  AutoComplete,
  Button,
  Form,
  Input,
  InputNumber,
  Radio,
  Select,
  message,
} from 'antd';
import { api } from '../../api';
import { ApiError } from '../../api/client';
import { queryKeys, useBoot } from '../../api/hooks';
import ConfirmOrderModal from '../../components/ConfirmOrderModal';
import { describeError } from '../../shared/errors';
import { estimateAmount, parseUserPrice } from '../../shared/fixedpoint';
import { formatMoney } from '../../shared/format';
import type {
  FutureFlag,
  MarginType,
  Order,
  OrderType,
  PlaceOrderRequest,
  Side,
} from '../../shared/types';
import { useSessionStore } from '../../stores/session';
import { useUiStore } from '../../stores/ui';
import { buildPlaceOrderRequest, validateDraft, type OrderDraft } from './orderDraft';

interface OrderFormValues {
  code: string;
  orderType: OrderType;
  price?: string;
  quantity?: number | null;
  marginType?: MarginType;
  futureFlag?: FutureFlag;
}

const ORDER_TYPE_OPTIONS: { value: OrderType; label: string }[] = [
  { value: 'limit', label: '限价' },
  { value: 'counterparty', label: '对手方最优' },
  { value: 'queue', label: '本方最优' },
  { value: 'market', label: '市价' },
];

const MARGIN_TYPE_OPTIONS: { value: MarginType; label: string }[] = [
  { value: 'collat_buy', label: '担保品买入' },
  { value: 'collat_sell', label: '担保品卖出' },
  { value: 'fin_buy', label: '融资买入' },
  { value: 'sec_sell', label: '融券卖出' },
  { value: 'buy_to_cover', label: '买券还券' },
  { value: 'direct_repay', label: '直接还款' },
];

const FUTURE_FLAG_OPTIONS: { value: FutureFlag; label: string }[] = [
  { value: 'open_long', label: '开多' },
  { value: 'open_short', label: '开空' },
  { value: 'close_long', label: '平多' },
  { value: 'close_short', label: '平空' },
  { value: 'close_today', label: '平今' },
];

export default function OrderEntryPanel() {
  const [form] = Form.useForm<OrderFormValues>();
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
  const bizType = useSessionStore((state) => state.bizType);
  const confirmOrder = useUiStore((state) => state.prefs.confirmOrder);
  const setActiveCode = useUiStore((state) => state.setActiveCode);
  const { data: boot } = useBoot();

  const [side, setSide] = useState<Side>('buy');
  const [errors, setErrors] = useState<Record<string, string>>({});
  const [submitError, setSubmitError] = useState<{
    title: string;
    detail: string;
  } | null>(null);
  const [request, setRequest] = useState<PlaceOrderRequest | null>(null);
  const [confirmOpen, setConfirmOpen] = useState(false);
  const submittingRef = useRef(false);

  const orderType = Form.useWatch('orderType', form) ?? 'limit';
  const codeInput = Form.useWatch('code', form);
  const priceInput = Form.useWatch('price', form);
  const quantity = Form.useWatch('quantity', form);
  const estimated =
    typeof priceInput === 'string' && typeof quantity === 'number'
      ? (() => {
          const price = parseUserPrice(priceInput);
          return price ? estimateAmount(price, quantity) : null;
        })()
      : null;

  // F1 买入、F2 卖出热键，符合交易员手感。
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === 'F1') {
        event.preventDefault();
        setSide('buy');
      }
      if (event.key === 'F2') {
        event.preventDefault();
        setSide('sell');
      }
    };
    window.addEventListener('keydown', onKeyDown);
    return () => window.removeEventListener('keydown', onKeyDown);
  }, []);

  // 代码输入匹配到目录后，行情概览跟随下单标的切换。
  useEffect(() => {
    if (codeInput && boot?.codes.some((item) => item.code === codeInput)) {
      try {
        setActiveCode(codeInput);
      } catch {
        // Test environments may provide a read-only storage shim; the form still remains usable.
      }
    }
  }, [boot?.codes, codeInput, setActiveCode]);

  // 切换资金账号后清理上一种账号类型专属字段。
  useEffect(() => {
    form.resetFields(['marginType', 'futureFlag']);
    setErrors({});
  }, [bizType, form]);

  const ordersKey = queryKeys.orders('today', acctId);

  const mutation = useMutation<
    Order,
    unknown,
    PlaceOrderRequest,
    { tempId: string }
  >({
    mutationFn: (input) => api.placeOrder(input),
    onMutate: (input) => {
      const tempId = `temp-${crypto.randomUUID()}`;
      const now = Date.now();
      const optimistic: Order = {
        orderId: tempId,
        clientOrderId: input.clientOrderId ?? tempId,
        acctId: input.acctId,
        bizType: input.bizType,
        code: input.code,
        codeName: boot?.codes.find((item) => item.code === input.code)?.name ?? '',
        side: input.side,
        orderType: input.orderType,
        price: input.price,
        quantity: input.quantity,
        filledQty: 0,
        avgPrice: null,
        status: 'pending',
        createdAt: now,
        updatedAt: now,
      };
      queryClient.setQueryData<Order[]>(ordersKey, (old) => [
        optimistic,
        ...(old ?? []),
      ]);
      return { tempId };
    },
    onSuccess: (order, _input, context) => {
      if (!context) {
        return;
      }
      queryClient.setQueryData<Order[]>(ordersKey, (old) => {
        const next: Order[] = [];
        let inserted = false;
        for (const item of old ?? []) {
          // The mock/real push stream may deliver the final order before the
          // mutation resolves. Replace either the optimistic row or that
          // streamed row, and drop any duplicate copy.
          const matchesTemp = item.orderId === context.tempId;
          const matchesFinal = item.orderId === order.orderId ||
            item.clientOrderId === order.clientOrderId;
          if (matchesTemp || matchesFinal) {
            if (!inserted) {
              next.push(order);
              inserted = true;
            }
            continue;
          }
          next.push(item);
        }
        if (!inserted) next.unshift(order);
        return next;
      });
    },
    onError: (error, _input, context) => {
      if (context) {
        queryClient.setQueryData<Order[]>(ordersKey, (old) =>
          (old ?? []).filter((item) => item.orderId !== context.tempId),
        );
      }
      const described =
        error instanceof ApiError
          ? describeError(error.code, error.message)
          : {
              title: '系统异常',
              detail: error instanceof Error ? error.message : '下单失败',
            };
      setSubmitError(described);
      void message.error(`${described.title}：${described.detail}`);
    },
    onSettled: () => {
      void queryClient.invalidateQueries({ queryKey: ordersKey });
    },
  });

  const onFinish = (values: OrderFormValues) => {
    if (!acctId) {
      return;
    }
    const draft: OrderDraft = {
      bizType,
      code: values.code ?? '',
      side,
      orderType: values.orderType ?? 'limit',
      priceInput: values.price ?? '',
      quantity: values.quantity ?? null,
      marginType: values.marginType ?? null,
      futureFlag: values.futureFlag ?? null,
    };
    const nextErrors = validateDraft(draft);
    setErrors(nextErrors);
    if (Object.keys(nextErrors).length > 0) {
      return;
    }
    setSubmitError(null);
    const nextRequest = buildPlaceOrderRequest(draft, acctId);
    setRequest(nextRequest);
    // 设置页可关闭二次确认；关闭后直接提交，连点仍由 submittingRef 拦截。
    if (confirmOrder) {
      setConfirmOpen(true);
    } else {
      submit(nextRequest);
    }
  };

  const submit = (input: PlaceOrderRequest) => {
    if (submittingRef.current) {
      return;
    }
    submittingRef.current = true;
    mutation.mutate({
      ...input,
      clientOrderId: input.clientOrderId ?? `WEB-${crypto.randomUUID()}`,
    }, {
      onSuccess: () => {
        setConfirmOpen(false);
        form.resetFields(['price', 'quantity']);
      },
      onError: () => {
        setConfirmOpen(false);
      },
      onSettled: () => {
        submittingRef.current = false;
      },
    });
  };

  const onConfirm = () => {
    if (!request) {
      return;
    }
    submit(request);
  };

  return (
    <section className="order-entry" data-testid="order-entry">
      <div className="order-entry-heading">
        <div>
          <span className="section-kicker">ORDER ENTRY</span>
          <h2>快速下单</h2>
        </div>
        <span className={`side-indicator ${side === 'buy' ? 'is-buy' : 'is-sell'}`}>
          {side === 'buy' ? '买入模式' : '卖出模式'}
        </span>
      </div>
      <Form<OrderFormValues>
        form={form}
        layout="vertical"
        requiredMark={false}
        initialValues={{ orderType: 'limit' }}
        onFinish={onFinish}
      >
        <Form.Item
          label="代码"
          name="code"
          validateStatus={errors.code ? 'error' : undefined}
          help={errors.code}
        >
          <AutoComplete
            options={(boot?.codes ?? []).map((item) => ({
              value: item.code,
              label: `${item.code} ${item.name}`,
            }))}
            filterOption={(input, option) =>
              String(option?.label ?? '').includes(input)
            }
            placeholder="代码 / 名称"
          />
        </Form.Item>

        <Form.Item label="方向">
          <Radio.Group
            value={side}
            onChange={(event) => setSide(event.target.value as Side)}
            optionType="button"
            buttonStyle="solid"
            options={[
              { value: 'buy', label: '买入' },
              { value: 'sell', label: '卖出' },
            ]}
          />
        </Form.Item>

        <Form.Item label="订单类型" name="orderType">
          <Select options={ORDER_TYPE_OPTIONS} />
        </Form.Item>

        <div className="order-entry-inline-fields">
          <Form.Item
            label="价格"
            name="price"
            validateStatus={errors.price ? 'error' : undefined}
            help={errors.price}
          >
            <Input
              disabled={orderType === 'market'}
              placeholder={orderType === 'market' ? '市价' : '请输入价格'}
            />
          </Form.Item>

          <Form.Item
            label="数量"
            name="quantity"
            validateStatus={errors.quantity ? 'error' : undefined}
            help={errors.quantity}
          >
            <InputNumber min={1} precision={0} style={{ width: '100%' }} />
          </Form.Item>
        </div>

        {bizType === 'margin' && (
          <Form.Item
            label="两融类型"
            name="marginType"
            validateStatus={errors.marginType ? 'error' : undefined}
            help={errors.marginType}
          >
            <Select options={MARGIN_TYPE_OPTIONS} placeholder="请选择两融类型" />
          </Form.Item>
        )}

        {bizType === 'future' && (
          <Form.Item
            label="开平"
            name="futureFlag"
            validateStatus={errors.futureFlag ? 'error' : undefined}
            help={errors.futureFlag}
          >
            <Select options={FUTURE_FLAG_OPTIONS} placeholder="请选择开平方向" />
          </Form.Item>
        )}

        <div className="order-estimate">
          预估金额：
          <span className="mono-number">{estimated ? formatMoney(estimated) : '—'}</span>
        </div>

        {submitError && (
          <div
            className="order-error"
            data-testid="order-error"
            title={`${submitError.title}：${submitError.detail}`}
          >
            {submitError.title}：{submitError.detail}
          </div>
        )}

        <Button
          type="primary"
          htmlType="submit"
          block
          className={side === 'buy' ? 'btn-buy' : 'btn-sell'}
          loading={mutation.isPending}
        >
          {side === 'buy' ? '买入' : '卖出'}
        </Button>
      </Form>

      <ConfirmOrderModal
        open={confirmOpen}
        request={request}
        loading={mutation.isPending}
        onCancel={() => setConfirmOpen(false)}
        onConfirm={onConfirm}
      />
    </section>
  );
}
