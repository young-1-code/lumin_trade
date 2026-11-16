import type {
  BizType,
  FutureFlag,
  MarginType,
  OrderType,
  PlaceOrderRequest,
  Side,
} from '../../shared/types';
import { parseUserPrice } from '../../shared/fixedpoint';

export interface OrderDraft {
  bizType: BizType;
  code: string;
  side: Side;
  orderType: OrderType;
  priceInput: string;
  quantity: number | null;
  marginType?: MarginType | null;
  futureFlag?: FutureFlag | null;
}

/** 返回「字段 → 错误文案」，空对象表示可以提交。 */
export function validateDraft(draft: OrderDraft): Record<string, string> {
  const errors: Record<string, string> = {};
  if (!draft.code.trim()) {
    errors.code = '请选择标的';
  }
  if (draft.orderType === 'limit') {
    const price = parseUserPrice(draft.priceInput);
    if (price === null || price === '0') {
      errors.price = '请输入价格';
    }
  }
  if (
    draft.quantity === null ||
    !Number.isInteger(draft.quantity) ||
    draft.quantity <= 0
  ) {
    errors.quantity = '数量必须为正整数';
  }
  if (draft.bizType === 'margin' && !draft.marginType) {
    errors.marginType = '请选择两融类型';
  }
  if (draft.bizType === 'future' && !draft.futureFlag) {
    errors.futureFlag = '请选择开平方向';
  }
  return errors;
}

export function buildPlaceOrderRequest(
  draft: OrderDraft,
  acctId: string,
): PlaceOrderRequest {
  const limit = draft.orderType === 'limit';
  return {
    acctId,
    bizType: draft.bizType,
    code: draft.code.trim(),
    side: draft.side,
    orderType: draft.orderType,
    price: limit ? parseUserPrice(draft.priceInput) : null,
    quantity: draft.quantity ?? 0,
    marginType: draft.bizType === 'margin' ? (draft.marginType ?? null) : null,
    futureFlag: draft.bizType === 'future' ? (draft.futureFlag ?? null) : null,
  };
}
