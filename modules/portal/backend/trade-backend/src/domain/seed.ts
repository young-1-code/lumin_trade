import type {
  Account,
  AuditLog,
  CodeInfo,
  Fill,
  Order,
  ParentOrder,
  RiskAlert,
  T0Instance,
  T0Params,
} from './types.js';

function makeT0Params(overrides: Partial<T0Params> = {}): T0Params {
  return {
    effectiveStartDate: '2000-01-01',
    effectiveEndDate: '2099-12-31',
    startTime: '09:30',
    endTime: '14:50',
    buySignalPpm: 1_000,
    sellSignalPpm: 1_000,
    qtyPerLevel: 100,
    maxDeviationQty: 1_000,
    bandStepPpm: 10_000,
    bandLevels: 3,
    confidenceLowPpm: 600_000,
    confidenceHighPpm: 750_000,
    signalStaleSeconds: 180,
    panicMovePpm: 20_000,
    forcedCloseAt: '14:55',
    signalSource: 'builtin',
    ...overrides,
  };
}

export const ACCOUNTS: Account[] = [
  { acctId: 'A1001', name: '自营现货账户', type: 'cash', bizType: 'spot' },
  { acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' },
  { acctId: 'A1003', name: '期货账户', type: 'future', bizType: 'future' },
];

export const CODES: CodeInfo[] = [
  { code: '600519', name: '贵州茅台', market: 'SH', lotSize: 100 },
  { code: '000001', name: '平安银行', market: 'SZ', lotSize: 100 },
  { code: '600000', name: '浦发银行', market: 'SH', lotSize: 100 },
  { code: '300750', name: '宁德时代', market: 'SZ', lotSize: 100 },
  { code: '601318', name: '中国平安', market: 'SH', lotSize: 100 },
  { code: '000858', name: '五粮液', market: 'SZ', lotSize: 100 },
  { code: '601888', name: '中国中免', market: 'SH', lotSize: 100 },
  { code: '002594', name: '比亚迪', market: 'SZ', lotSize: 100 },
  { code: '600036', name: '招商银行', market: 'SH', lotSize: 100 },
  { code: '510300', name: '沪深300ETF', market: 'SH', lotSize: 100 },
  { code: 'IF2412', name: '沪深300股指2512', market: 'CFFEX', lotSize: 1 },
  { code: 'IH2412', name: '上证50股指2512', market: 'CFFEX', lotSize: 1 },
];

// Captured symbols are the default replay universe. IF2412 remains available
// in the code catalog for order-flow tests, but has no captured sample.
export const WATCHLIST = ['600519', '000001', '300750', '601318', '000858', '510300'];

/** 基准价，万分之一定点。 */
export const PRICE_BASE: Record<string, string> = {
  '600519': '16880000',
  '000001': '1140000',
  '600000': '820000',
  '300750': '25600000',
  '601318': '5600000',
  '000858': '14200000',
  '601888': '6800000',
  '002594': '28500000',
  '600036': '3600000',
  '510300': '410000',
  IF2412: '39500000',
  IH2412: '26800000',
};

export function codeName(code: string): string {
  return CODES.find((item) => item.code === code)?.name ?? code;
}

export function seedOrders(base: number): Order[] {
  return [
    {
      orderId: 'ORD-1001',
      clientOrderId: 'C-1001',
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      codeName: '贵州茅台',
      side: 'buy',
      orderType: 'limit',
      price: '16800000',
      quantity: 100,
      filledQty: 100,
      avgPrice: '16800000',
      status: 'filled',
      createdAt: base - 3_600_000,
      updatedAt: base - 3_500_000,
    },
    {
      orderId: 'ORD-1002',
      clientOrderId: 'C-1002',
      acctId: 'A1001',
      bizType: 'spot',
      code: '000001',
      codeName: '平安银行',
      side: 'buy',
      orderType: 'limit',
      price: '1140000',
      quantity: 1000,
      filledQty: 400,
      avgPrice: '1140000',
      status: 'partial',
      createdAt: base - 2_400_000,
      updatedAt: base - 1_800_000,
    },
    {
      orderId: 'ORD-1003',
      clientOrderId: 'C-1003',
      acctId: 'A1001',
      bizType: 'spot',
      code: '300750',
      codeName: '宁德时代',
      side: 'sell',
      orderType: 'limit',
      price: '25600000',
      quantity: 200,
      filledQty: 0,
      avgPrice: null,
      status: 'submitted',
      createdAt: base - 1_200_000,
      updatedAt: base - 1_200_000,
    },
    {
      orderId: 'ORD-1004',
      clientOrderId: 'C-1004',
      acctId: 'A1001',
      bizType: 'spot',
      code: '600000',
      codeName: '浦发银行',
      side: 'buy',
      orderType: 'limit',
      price: '820000',
      quantity: 500,
      filledQty: 0,
      avgPrice: null,
      status: 'rejected',
      rejectReason: '风控拦截：单笔委托金额超限',
      errorCode: 33002,
      createdAt: base - 900_000,
      updatedAt: base - 900_000,
    },
  ];
}

export function seedFills(base: number): Fill[] {
  return [
    {
      fillId: 'FILL-1001',
      orderId: 'ORD-1001',
      acctId: 'A1001',
      code: '600519',
      codeName: '贵州茅台',
      side: 'buy',
      price: '16800000',
      quantity: 100,
      amount: '1680000000',
      tradedAt: base - 3_500_000,
    },
    {
      fillId: 'FILL-1002',
      orderId: 'ORD-1002',
      acctId: 'A1001',
      code: '000001',
      codeName: '平安银行',
      side: 'buy',
      price: '1140000',
      quantity: 400,
      amount: '456000000',
      tradedAt: base - 1_800_000,
    },
    {
      fillId: 'FILL-1003',
      orderId: 'ORD-2001',
      acctId: 'A1002',
      code: '600519',
      codeName: '贵州茅台',
      side: 'sell',
      price: '16880000',
      quantity: 100,
      amount: '1688000000',
      tradedAt: base - 900_000,
    },
  ];
}

export function seedParents(base: number): ParentOrder[] {
  return [
    {
      parentId: 'P-2001',
      name: '茅台买入',
      acctId: 'A1001',
      bizType: 'spot',
      code: '600519',
      codeName: '贵州茅台',
      side: 'buy',
      targetQty: 50_000,
      filledQty: 32_000,
      progressPpm: 640_000,
      status: 'RUNNING',
      benchmarkPrice: '16880000',
      avgPrice: '16882000',
      slippagePpm: -1200,
      createdAt: base - 5_400_000,
      updatedAt: base - 60_000,
      signalParams: { 算法: 'VWAP', 时间窗: '09:30-14:30', 价格上限: '1700.00' },
    },
    {
      parentId: 'P-2002',
      name: '平安卖出',
      acctId: 'A1001',
      bizType: 'spot',
      code: '000001',
      codeName: '平安银行',
      side: 'sell',
      targetQty: 20_000,
      filledQty: 20_000,
      progressPpm: 1_000_000,
      status: 'FINISHED',
      benchmarkPrice: '1140000',
      avgPrice: '1142000',
      slippagePpm: 1750,
      createdAt: base - 86_400_000,
      updatedAt: base - 80_000_000,
      signalParams: { 算法: 'TWAP', 时间窗: '09:30-11:30', 价格上限: '未设置' },
    },
    {
      parentId: 'P-2003',
      name: '宁德时代增持',
      acctId: 'A1001',
      bizType: 'spot',
      code: '300750',
      codeName: '宁德时代',
      side: 'buy',
      targetQty: 8_000,
      filledQty: 3_200,
      progressPpm: 400_000,
      status: 'PAUSED',
      benchmarkPrice: '25600000',
      avgPrice: '25580000',
      slippagePpm: 780,
      createdAt: base - 7_200_000,
      updatedAt: base - 600_000,
      signalParams: { 算法: 'VWAP', 时间窗: '13:00-14:57', 价格上限: '260.00' },
    },
  ];
}

export function seedInstances(base: number): T0Instance[] {
  return [
    {
      instanceId: 'T0-3001',
      code: '600519',
      codeName: '贵州茅台',
      acctId: 'A1001',
      status: 'RUNNING',
      baseQty: 2_000,
      buyQty: 2_000,
      sellQty: 2_000,
      netExposure: 0,
      exposureLimit: 0,
      tReturnPpm: 19_200,
      pnl: '384000000',
      signalCount: 32,
      forcedCloseAt: '14:55',
      params: makeT0Params({ maxDeviationQty: 2_000 }),
      updatedAt: base - 30_000,
    },
    {
      instanceId: 'T0-3002',
      code: '300750',
      codeName: '宁德时代',
      acctId: 'A1001',
      status: 'PAUSED',
      baseQty: 1_000,
      buyQty: 600,
      sellQty: 400,
      netExposure: 200,
      exposureLimit: 300,
      tReturnPpm: -4_500,
      pnl: '-115200000',
      signalCount: 8,
      forcedCloseAt: '14:55',
      params: makeT0Params({ maxDeviationQty: 300 }),
      updatedAt: base - 900_000,
    },
  ];
}

export function seedAlerts(base: number): RiskAlert[] {
  return [
    {
      alertId: 'ALERT-1',
      level: 'D1',
      acctId: 'A1001',
      code: '600000',
      rule: 'G3-数量闸',
      message: '单笔委托金额超限，已拦截',
      ts: base - 900_000,
      read: false,
    },
    {
      alertId: 'ALERT-2',
      level: 'D0',
      acctId: 'A1001',
      code: '600519',
      rule: 'M2-盘中监控',
      message: '价格偏离基准超过 1%',
      ts: base - 1_800_000,
      read: true,
    },
  ];
}

export function seedAudits(base: number): AuditLog[] {
  return [
    {
      logId: 'LOG-1',
      actor: 'trader01',
      acctId: 'A1001',
      action: 'placeOrder',
      target: 'ORD-1001',
      detail: '买入 600519 100 股',
      ts: base - 3_600_000,
    },
    {
      logId: 'LOG-2',
      actor: 'trader01',
      acctId: 'A1001',
      action: 'parent.pause',
      target: 'P-2003',
      detail: '暂停母单「宁德时代增持」',
      ts: base - 600_000,
    },
  ];
}
