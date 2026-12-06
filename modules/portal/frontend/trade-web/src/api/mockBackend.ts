import type {
  Account,
  AuditLog,
  BootData,
  CancelBatchFilter,
  ChildOrder,
  CodeInfo,
  CreateParentRequest,
  CreateT0Request,
  Fill,
  MarginType,
  Order,
  OrderQuery,
  ParentAction,
  ParentDetail,
  ParentOrder,
  ParentStatus,
  PlaceOrderRequest,
  PositionsData,
  Quote,
  RiskAlert,
  T0Action,
  T0Detail,
  T0Instance,
  T0Params,
  T0Signal,
  KlineBar,
  KlineInterval,
} from '../shared/types';
import { ApiError, type EventListener, type EventSource, type RestApi } from './client';
import {
  canTransitionT0,
  canTransition,
  nextParentStatus,
  nextT0Status,
} from '../features/parent-order/stateMachine';

const ACCOUNTS: Account[] = [
  { acctId: 'A1001', name: '自营现货账户', type: 'cash', bizType: 'spot' },
  { acctId: 'A1002', name: '两融信用账户', type: 'margin', bizType: 'margin' },
  { acctId: 'A1003', name: '期货账户', type: 'future', bizType: 'future' },
];

const CODES: CodeInfo[] = [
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

const WATCHLIST = ['600519', '000001', '300750', 'IF2412'];

const PRICE_BASE: Record<string, number> = {
  '600519': 16_880_000,
  '000001': 1_150_000,
  '600000': 830_000,
  '300750': 25_460_000,
  '601318': 5_620_000,
  '000858': 14_260_000,
  '601888': 7_180_000,
  '002594': 28_900_000,
  '600036': 4_320_000,
  '510300': 392_000,
  IF2412: 398_600_000,
  IH2412: 269_800_000,
};

const codeName = (code: string) => CODES.find((item) => item.code === code)?.name ?? code;

const MARGIN_TYPE_VALUES: readonly MarginType[] = [
  'collat_buy',
  'collat_sell',
  'fin_buy',
  'sec_sell',
  'buy_to_cover',
  'direct_repay',
];

const MARGIN_BUY_TYPES: ReadonlySet<MarginType> = new Set([
  'collat_buy',
  'fin_buy',
  'buy_to_cover',
]);

const MARGIN_TYPE_TEXT: Record<MarginType, string> = {
  collat_buy: '担保品买入',
  collat_sell: '担保品卖出',
  fin_buy: '融资买入',
  sec_sell: '融券卖出',
  buy_to_cover: '买券还券',
  direct_repay: '直接还款',
};

function isMarginType(value: unknown): value is MarginType {
  return typeof value === 'string' && MARGIN_TYPE_VALUES.includes(value as MarginType);
}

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
    forcedCloseAt: '14:50',
    signalSource: 'builtin',
    ...overrides,
  };
}

function makeEvents() {
  const listeners = new Set<EventListener>();
  const events: EventSource = {
    subscribe(listener) {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
      };
    },
  };
  const emit = (topic: string, payload: unknown, type = 'update') => {
    for (const listener of [...listeners]) {
      listener(topic, payload, type);
    }
  };
  return { events, emit };
}

function makeId(prefix: string, counter: number): string {
  return `${prefix}-${Date.now().toString(36)}-${counter.toString(36)}`;
}

function seedOrders(base: number): Order[] {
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
    {
      orderId: 'ORD-1005',
      clientOrderId: 'C-1005',
      acctId: 'A1002',
      bizType: 'margin',
      code: '601318',
      codeName: '中国平安',
      side: 'buy',
      orderType: 'limit',
      price: '5600000',
      quantity: 300,
      filledQty: 0,
      avgPrice: null,
      status: 'submitted',
      createdAt: base - 600_000,
      updatedAt: base - 600_000,
    },
    {
      orderId: 'ORD-1008',
      clientOrderId: 'C-1008',
      acctId: 'A1002',
      bizType: 'margin',
      code: '601318',
      codeName: '中国平安',
      side: 'buy',
      orderType: 'limit',
      price: '5610000',
      quantity: 100,
      filledQty: 0,
      avgPrice: null,
      status: 'pending',
      createdAt: base - 500_000,
      updatedAt: base - 500_000,
    },
    {
      orderId: 'ORD-1006',
      clientOrderId: 'C-1006',
      acctId: 'A1003',
      bizType: 'future',
      code: 'IF2412',
      codeName: '沪深300股指2512',
      side: 'buy',
      orderType: 'limit',
      price: '398000000',
      quantity: 2,
      filledQty: 1,
      avgPrice: '398000000',
      status: 'partial',
      createdAt: base - 400_000,
      updatedAt: base - 300_000,
    },
    {
      orderId: 'ORD-1007',
      clientOrderId: 'C-1007',
      acctId: 'A1001',
      bizType: 'spot',
      code: '000858',
      codeName: '五粮液',
      side: 'sell',
      orderType: 'market',
      price: null,
      quantity: 100,
      filledQty: 0,
      avgPrice: null,
      status: 'cancelled',
      createdAt: base - 200_000,
      updatedAt: base - 100_000,
    },
  ];
}

function seedFills(base: number): Fill[] {
  return [
    {
      fillId: 'FILL-1',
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
      fillId: 'FILL-2',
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
      fillId: 'FILL-3',
      orderId: 'ORD-1006',
      acctId: 'A1003',
      code: 'IF2412',
      codeName: '沪深300股指2512',
      side: 'buy',
      price: '398000000',
      quantity: 1,
      amount: '398000000',
      tradedAt: base - 300_000,
    },
  ];
}

function makeChildren(parentId: string, parent: ParentOrder): ChildOrder[] {
  const count = parent.status === 'PENDING' ? 0 : 4;
  const children: ChildOrder[] = [];
  const chunk = Math.max(1, Math.floor(parent.targetQty / 4));
  for (let i = 0; i < count; i += 1) {
    const filled = parent.status === 'FINISHED' || i < 2 ? chunk : 0;
    children.push({
      orderId: `${parentId}-C${i + 1}`,
      clientOrderId: `${parentId}-Q${i + 1}`,
      parentId,
      acctId: parent.acctId,
      bizType: parent.bizType,
      code: parent.code,
      codeName: parent.codeName,
      side: parent.side,
      orderType: 'limit',
      price: parent.benchmarkPrice,
      quantity: chunk,
      filledQty: filled,
      avgPrice: filled > 0 ? parent.avgPrice : null,
      status: filled === chunk ? 'filled' : filled > 0 ? 'partial' : 'submitted',
      createdAt: parent.createdAt + (i + 1) * 60_000,
      updatedAt: parent.updatedAt,
    });
  }
  return children;
}

function seedParents(base: number): ParentOrder[] {
  const make = (
    parentId: string,
    name: string,
    code: string,
    side: ParentOrder['side'],
    status: ParentStatus,
    targetQty: number,
    filledQty: number,
  ): ParentOrder => ({
    parentId,
    name,
    acctId: 'A1001',
    bizType: 'spot',
    code,
    codeName: codeName(code),
    side,
    targetQty,
    filledQty,
    progressPpm: Math.round((filledQty / targetQty) * 1_000_000),
    status,
    benchmarkPrice: String(PRICE_BASE[code] ?? 1_000_000),
    avgPrice: String(PRICE_BASE[code] ?? 1_000_000),
    slippagePpm: 120,
    createdAt: base - 7_200_000,
    updatedAt: base - 120_000,
    signalParams: {
      算法: 'TWAP',
      时间窗: '09:30-14:30',
      单笔上限: '20000',
      价格上限: '基准价 + 0.5%',
    },
  });
  return [
    make('P-2001', '茅台建仓-1112', '600519', 'buy', 'PENDING', 10_000, 0),
    make('P-2002', '平安银行减仓', '000001', 'sell', 'RUNNING', 50_000, 23_400),
    make('P-2003', '宁德时代增持', '300750', 'buy', 'PAUSED', 8_000, 3_200),
    make('P-2004', 'ETF 调仓', '510300', 'buy', 'FINISHED', 200_000, 200_000),
  ];
}

function seedInstances(base: number): T0Instance[] {
  return [
    {
      instanceId: 'T0-3001',
      code: '600519',
      codeName: '贵州茅台',
      acctId: 'A1001',
      status: 'LOADED',
      baseQty: 1_000,
      buyQty: 0,
      sellQty: 0,
      netExposure: 1_000,
      exposureLimit: 5_000,
      tReturnPpm: 0,
      pnl: '0',
      signalCount: 0,
      forcedCloseAt: '14:50',
      params: makeT0Params({ maxDeviationQty: 1_000 }),
      updatedAt: base - 60_000,
    },
    {
      instanceId: 'T0-3002',
      code: '000001',
      codeName: '平安银行',
      acctId: 'A1001',
      status: 'RUNNING',
      baseQty: 20_000,
      buyQty: 6_000,
      sellQty: 4_500,
      netExposure: 21_500,
      exposureLimit: 20_000,
      tReturnPpm: 8_420,
      pnl: '128000000',
      signalCount: 17,
      forcedCloseAt: '14:50',
      params: makeT0Params({ maxDeviationQty: 20_000 }),
      updatedAt: base - 5_000,
    },
    {
      instanceId: 'T0-3003',
      code: '300750',
      codeName: '宁德时代',
      acctId: 'A1001',
      status: 'PAUSED',
      baseQty: 800,
      buyQty: 100,
      sellQty: 300,
      netExposure: 600,
      exposureLimit: 5_000,
      tReturnPpm: -1_250,
      pnl: '-25600000',
      signalCount: 9,
      forcedCloseAt: '14:50',
      params: makeT0Params({ maxDeviationQty: 5_000 }),
      updatedAt: base - 30_000,
    },
    {
      instanceId: 'T0-3004',
      code: '601318',
      codeName: '中国平安',
      acctId: 'A1001',
      status: 'FINISHED',
      baseQty: 5_000,
      buyQty: 2_000,
      sellQty: 2_000,
      netExposure: 5_000,
      exposureLimit: 10_000,
      tReturnPpm: 3_100,
      pnl: '480000000',
      signalCount: 24,
      forcedCloseAt: '14:50',
      params: makeT0Params({ maxDeviationQty: 10_000 }),
      updatedAt: base - 900_000,
    },
  ];
}

function seedAlerts(base: number): RiskAlert[] {
  return [
    {
      alertId: 'ALERT-1',
      level: 'D0',
      code: '600519',
      rule: '单笔金额上限',
      message: '委托金额 168.8 万，超过单笔 100 万上限',
      ts: base - 60_000,
      read: false,
    },
    {
      alertId: 'ALERT-2',
      level: 'D1',
      code: '000001',
      rule: '持仓集中度',
      message: '单一标的自营持仓占比 18.2%，接近 20% 阈值',
      ts: base - 300_000,
      read: false,
    },
    {
      alertId: 'ALERT-3',
      level: 'D2',
      rule: '日内回撤',
      message: '组合日内回撤 72bp，触及 D2 提示线',
      ts: base - 600_000,
      read: true,
    },
    {
      alertId: 'ALERT-4',
      level: 'D5',
      rule: '盘前任务',
      message: '今日算法母单清单已生成（4 笔）',
      ts: base - 3_600_000,
      read: true,
    },
  ];
}

function seedAudit(base: number): AuditLog[] {
  return [
    {
      logId: 'LOG-1',
      actor: 'trader01',
      action: 'place_order',
      target: 'ORD-1001',
      detail: '现货 600519 买入 100',
      ts: base - 3_600_000,
    },
    {
      logId: 'LOG-2',
      actor: 'trader01',
      action: 'pause_parent',
      target: 'P-2003',
      detail: '暂停母单「宁德时代增持」',
      ts: base - 600_000,
    },
  ];
}

function makePositions(acctId: string): PositionsData {
  const positions = [
    { code: '600519', qty: 500, avgCost: 16000000n, last: 16880000n },
    { code: '000001', qty: 20_000, avgCost: 1_100_000n, last: 1_150_000n },
    { code: '300750', qty: 800, avgCost: 24_000_000n, last: 25_460_000n },
  ].map((item) => {
    const marketValue = item.last * BigInt(item.qty);
    const pnl = (item.last - item.avgCost) * BigInt(item.qty);
    const pnlPpm = Number(((item.last - item.avgCost) * 1_000_000n) / item.avgCost);
    return {
      acctId,
      code: item.code,
      codeName: codeName(item.code),
      qty: item.qty,
      availableQty: item.qty,
      avgCost: item.avgCost.toString(),
      last: item.last.toString(),
      marketValue: marketValue.toString(),
      pnl: pnl.toString(),
      pnlPpm,
    };
  });

  const marketValue = positions.reduce((sum, item) => sum + BigInt(item.marketValue), 0n);

  return {
    positions,
    funds: {
      acctId,
      available: '12500000000',
      frozen: '3200000000',
      marketValue: marketValue.toString(),
      totalAsset: (12_500_000_000n + 3_200_000_000n + marketValue).toString(),
    },
    marginDebt:
      acctId === 'A1002'
        ? {
            acctId,
            debtBalance: '4800000000',
            interest: '1230000',
            maintenanceRatioPpm: 2_630_000,
          }
        : null,
  };
}

export interface MockBackend {
  api: RestApi;
  events: EventSource;
  /** 测试/演示用：直接向订阅者推送一条 WS 主题事件。 */
  emit(topic: string, payload: unknown, type?: string): void;
  reset(): void;
  tickQuotes(): void;
}

export function createMockBackend(): MockBackend {
  const { events, emit } = makeEvents();
  const base = Date.now();
  let orders = seedOrders(base);
  let fills = seedFills(base);
  let parents = seedParents(base);
  let instances = seedInstances(base);
  let alerts = seedAlerts(base);
  let audits = seedAudit(base);
  let orderCounter = 0;
  let tick = 0;
  const lastQuotes = new Map<string, Quote>();

  const findOrder = (orderId: string): Order => {
    const order = orders.find((item) => item.orderId === orderId);
    if (!order) {
      throw new ApiError(20002, '委托不存在');
    }
    return order;
  };

  const makeQuote = (code: string): Quote => {
    const previous = lastQuotes.get(code);
    if (previous) {
      return previous;
    }
    const basePrice = PRICE_BASE[code] ?? 1_000_000;
    const quote: Quote = {
      code,
      last: String(basePrice),
      prevClose: String(basePrice),
      changePpm: 0,
      bids: Array.from({ length: 5 }, (_, i) => ({
        price: String(basePrice - (i + 1) * 1000),
        qty: 100 * (i + 1),
      })),
      asks: Array.from({ length: 5 }, (_, i) => ({
        price: String(basePrice + (i + 1) * 1000),
        qty: 100 * (i + 1),
      })),
      ts: base,
    };
    lastQuotes.set(code, quote);
    return quote;
  };

  const api: RestApi = {
    async login(input) {
      if (!input.username || !input.password) {
        throw new ApiError(10001, '账号或密码不能为空');
      }
      if (!/^\d{6}$/.test(input.totp)) {
        throw new ApiError(10001, '动态验证码应为 6 位数字');
      }
      return {
        user: { userId: 'U-TRADER', name: input.username, roles: ['trader'] },
        token: `mock-session-${Date.now()}`,
        wsToken: `mock-ws-${Date.now()}`,
        accounts: ACCOUNTS,
      };
    },

    async logout() {
      return;
    },

    async boot(): Promise<BootData> {
      return {
        accounts: ACCOUNTS.map((item) => ({ ...item })),
        codes: CODES.map((item) => ({ ...item })),
        watchlist: [...WATCHLIST],
        orders: orders.map((item) => ({ ...item })),
        serverTime: Date.now(),
      };
    },

    async quotes(code) {
      if (!CODES.some((item) => item.code === code)) {
        throw new ApiError(10002, '标的不存在');
      }
      return makeQuote(code);
    },

    async bars(code: string, interval: KlineInterval, limit = 2_000): Promise<KlineBar[]> {
      if (!CODES.some((item) => item.code === code)) {
        throw new ApiError(10002, '标的不存在');
      }
      const base = PRICE_BASE[code] ?? 1_000_000;
      const count = Math.min(Math.max(limit, 1), 30);
      const stepNs = interval === '1d' ? 86_400_000_000_000 :
        interval === '30m' ? 1_800_000_000_000 : interval === '60m' ? 3_600_000_000_000 :
          interval === '5m' ? 300_000_000_000 : 60_000_000_000;
      return Array.from({ length: count }, (_, index) => {
        const start = BigInt(Date.now()) * 1_000_000n - BigInt(count - index) * BigInt(stepNs);
        const drift = Math.round(Math.sin(index / 3) * base * 0.004);
        const open = base + drift;
        const close = open + Math.round(Math.cos(index / 2) * base * 0.002);
        const high = Math.max(open, close) + Math.round(base * 0.001);
        const low = Math.min(open, close) - Math.round(base * 0.001);
        return {
          symbol: code, interval, trading_day: new Date(Number(start / 1_000_000n)).toISOString().slice(0, 10),
          bucket_start_ns: String(start), bucket_end_ns: String(start + BigInt(stepNs)),
          open_e4: String(open), high_e4: String(high), low_e4: String(low), close_e4: String(close),
          volume: String(100 + index * 10), amount_e4: String((100 + index * 10) * close),
          source_seq_first: String(index + 1), source_seq_last: String(index + 1), status: 'normal',
          is_final: index < count - 1, version: 1, updated_ts_ns: String(start + BigInt(stepNs)), quality: 'mock',
        };
      });
    },

    async placeOrder(input: PlaceOrderRequest) {
      if (!ACCOUNTS.some((item) => item.acctId === input.acctId)) {
        throw new ApiError(10004, '账户不存在');
      }
      if (!CODES.some((item) => item.code === input.code)) {
        throw new ApiError(10002, '标的不存在');
      }
      if (input.code === '600000') {
        throw new ApiError(20001, '柜台拒绝：该标的暂停交易');
      }
      if (!Number.isInteger(input.quantity) || input.quantity <= 0) {
        throw new ApiError(10001, '数量必须为正整数');
      }
      if (input.orderType === 'limit' && (!input.price || !/^\d+$/.test(input.price) || input.price === '0')) {
        throw new ApiError(10001, '限价单必须填写价格');
      }
      // 模拟柜台回报时延：真实链路同样是异步回报，前端「待报」乐观态需要这段窗口。
      await new Promise<void>((resolve) => {
        setTimeout(resolve, 500);
      });
      const stamp = Date.now();
      orderCounter += 1;
      const order: Order = {
        orderId: makeId('ORD', orderCounter),
        clientOrderId: input.clientOrderId ?? makeId('C', orderCounter),
        acctId: input.acctId,
        bizType: input.bizType,
        code: input.code,
        codeName: codeName(input.code),
        side: input.side,
        orderType: input.orderType,
        price: input.price,
        quantity: input.quantity,
        filledQty: 0,
        avgPrice: null,
        status: 'submitted',
        createdAt: stamp,
        updatedAt: stamp,
      };
      orders = [order, ...orders];
      emit(`orders:${input.acctId}`, { ...order });
      emit(`account:${input.acctId}`, { kind: 'order', order: { ...order } });
      return order;
    },

    async cancelOrder(orderId) {
      const order = findOrder(orderId);
      if (order.status === 'filled') {
        throw new ApiError(20003, '委托已成交，无法撤单');
      }
      if (order.status === 'cancelled') {
        throw new ApiError(40003, '非法状态迁移：委托已撤销');
      }
      order.status = 'cancelled';
      order.updatedAt = Date.now();
      emit(`orders:${order.acctId}`, { ...order });
    },

    async cancelBatch(filter: CancelBatchFilter) {
      const targets = orders.filter((order) => {
        if (filter.ids?.length) {
          return filter.ids.includes(order.orderId);
        }
        if (filter.acctId && order.acctId !== filter.acctId) {
          return false;
        }
        if (filter.bizType && order.bizType !== filter.bizType) {
          return false;
        }
        if (filter.code && order.code !== filter.code) {
          return false;
        }
        return order.status === 'submitted' || order.status === 'partial';
      });
      let cancelled = 0;
      for (const order of targets) {
        if (order.status === 'filled') {
          continue;
        }
        order.status = 'cancelled';
        order.updatedAt = Date.now();
        cancelled += 1;
        emit(`orders:${order.acctId}`, { ...order });
      }
      return { cancelled };
    },

    async listOrders(query: OrderQuery) {
      return orders
        .filter((order) => !query.acctId || order.acctId === query.acctId)
        .filter((order) => !query.status || order.status === query.status)
        .map((order) => ({ ...order }))
        .sort((a, b) => b.createdAt - a.createdAt);
    },

    async listFills(date: string, acctId?: string) {
      void date;
      return fills
        .filter((item) => !acctId || item.acctId === acctId)
        .map((item) => ({ ...item }));
    },

    async positions(acctId: string) {
      if (!ACCOUNTS.some((item) => item.acctId === acctId)) {
        throw new ApiError(10004, '账户不存在');
      }
      return makePositions(acctId);
    },

    async listParents(query: { status?: ParentStatus }) {
      return parents
        .filter((parent) => !query.status || parent.status === query.status)
        .map((parent) => ({ ...parent }));
    },

    async getParent(parentId: string): Promise<ParentDetail> {
      const parent = parents.find((item) => item.parentId === parentId);
      if (!parent) {
        throw new ApiError(20002, '母单不存在');
      }
      const children = makeChildren(parentId, parent);
      const points = Array.from({ length: 20 }, (_, i) => ({
        ts: parent.createdAt + i * 120_000,
        filled: Math.round((parent.filledQty * (i + 1)) / 20),
        benchmark: parent.benchmarkPrice,
      }));
      return { parent: { ...parent }, children, progressSeries: points };
    },

    async createParent(input: CreateParentRequest) {
      if (!input.name || !input.code) {
        throw new ApiError(10001, '名称与代码不能为空');
      }
      if (!Number.isInteger(input.targetQty) || input.targetQty <= 0) {
        throw new ApiError(10001, '目标数量必须为正整数');
      }
      if (input.side !== 'buy' && input.side !== 'sell') {
        throw new ApiError(10001, '母单方向无效');
      }
      if (input.benchmark !== 'TWAP' && input.benchmark !== 'POV' && input.benchmark !== 'VWAP' && input.benchmark !== 'SMART') {
        throw new ApiError(10001, '算法类型无效');
      }
      if (!CODES.some((item) => item.code === input.code)) {
        throw new ApiError(10002, '标的不存在');
      }
      if (input.bizType === 'future') {
        throw new ApiError(10001, '期货账号暂不支持算法拆单');
      }
      const marginType = input.bizType === 'margin' ? input.marginType : null;
      if (input.bizType === 'margin' && !isMarginType(marginType)) {
        throw new ApiError(10001, '两融母单必须选择交易方向');
      }
      if (marginType && input.side !== (MARGIN_BUY_TYPES.has(marginType) ? 'buy' : 'sell')) {
        throw new ApiError(10001, '母单方向与两融交易方向不一致');
      }
      const stamp = Date.now();
      orderCounter += 1;
      const parent: ParentOrder = {
        parentId: makeId('P', orderCounter),
        name: input.name,
        acctId: input.acctId,
        bizType: input.bizType,
        code: input.code,
        codeName: codeName(input.code),
        side: input.side,
        marginType,
        targetQty: input.targetQty,
        filledQty: 0,
        progressPpm: 0,
        status: 'PENDING',
        benchmarkPrice: String(PRICE_BASE[input.code] ?? 1_000_000),
        avgPrice: '0',
        slippagePpm: 0,
        createdAt: stamp,
        updatedAt: stamp,
        signalParams: {
          算法: input.benchmark,
          时间窗: `${input.startTime}-${input.endTime}`,
          价格上限: input.priceLimit || '未设置',
          ...(marginType ? { 两融方向: MARGIN_TYPE_TEXT[marginType] } : {}),
        },
      };
      parents = [parent, ...parents];
      emit(`parent:${parent.parentId}`, { ...parent });
      return parent;
    },

    async parentAction(
      parentId: string,
      action: ParentAction,
      params?: Record<string, unknown>,
    ) {
      const parent = parents.find((item) => item.parentId === parentId);
      if (!parent) {
        throw new ApiError(20002, '母单不存在');
      }
      if (!canTransition(parent.status, action)) {
        throw new ApiError(40003, '非法状态迁移');
      }
      if (action === 'amend') {
        const remainingQty = Number(params?.remainingQty);
        if (!Number.isInteger(remainingQty) || remainingQty <= 0) {
          throw new ApiError(40001, '剩余量必须为正整数');
        }
        parent.targetQty = parent.filledQty + remainingQty;
        parent.progressPpm = Math.round(
          (parent.filledQty / parent.targetQty) * 1_000_000,
        );
        if (typeof params?.priceLimit === 'string') {
          parent.signalParams['价格上限'] = params.priceLimit || '未设置';
        }
        const timeWindow = params?.timeWindow;
        if (typeof timeWindow === 'string' && timeWindow.trim()) {
          parent.signalParams['时间窗'] = timeWindow.trim();
        }
      }
      parent.status = nextParentStatus(parent.status, action);
      parent.updatedAt = Date.now();
      if (parent.status === 'FINISHED') {
        parent.filledQty = parent.targetQty;
        parent.progressPpm = 1_000_000;
      }
      emit(`parent:${parent.parentId}`, { ...parent });
      return { ...parent };
    },

    async listInstances(date?: string) {
      void date;
      return instances.map((item) => ({ ...item }));
    },

    async createT0(input: CreateT0Request) {
      if (!ACCOUNTS.some((item) => item.acctId === input.acctId)) {
        throw new ApiError(10004, '账户不存在');
      }
      if (!CODES.some((item) => item.code === input.code)) {
        throw new ApiError(10002, '标的不存在');
      }
      if (!Number.isInteger(input.baseQty) || input.baseQty <= 0) {
        throw new ApiError(10001, '底仓数量必须为正整数');
      }
      if (!Number.isInteger(input.buySignalPpm) || input.buySignalPpm < 0) {
        throw new ApiError(10001, '买入信号阈值必须为非负整数');
      }
      if (!Number.isInteger(input.sellSignalPpm) || input.sellSignalPpm < 0) {
        throw new ApiError(10001, '卖出信号阈值必须为非负整数');
      }
      const params = makeT0Params({
        ...input.params,
        buySignalPpm: input.buySignalPpm,
        sellSignalPpm: input.sellSignalPpm,
      });
      if (!Number.isInteger(params.qtyPerLevel) || params.qtyPerLevel <= 0) {
        throw new ApiError(10001, '单档下单量必须为正整数');
      }
      if (!Number.isInteger(params.maxDeviationQty) || params.maxDeviationQty < 0) {
        throw new ApiError(10001, '日内敞口上限必须为非负整数');
      }
      if (!Number.isInteger(params.bandStepPpm) || params.bandStepPpm <= 0) {
        throw new ApiError(10001, '价格保护带必须为正整数');
      }
      if (!Number.isInteger(params.bandLevels) || params.bandLevels < 1 || params.bandLevels > 20) {
        throw new ApiError(10001, '网格档位必须为 1 到 20');
      }
      if (
        !Number.isInteger(params.confidenceLowPpm) ||
        !Number.isInteger(params.confidenceHighPpm) ||
        params.confidenceLowPpm < 0 ||
        params.confidenceHighPpm > 1_000_000 ||
        params.confidenceLowPpm > params.confidenceHighPpm
      ) {
        throw new ApiError(10001, '信号置信度区间无效');
      }
      if (!Number.isInteger(params.signalStaleSeconds) || params.signalStaleSeconds <= 0) {
        throw new ApiError(10001, '信号有效期必须为正整数');
      }
      if (!/^([01]\d|2[0-3]):[0-5]\d$/.test(params.forcedCloseAt)) {
        throw new ApiError(10001, '强平时间格式应为 HH:mm');
      }
      if (
        !/^([01]\d|2[0-3]):[0-5]\d$/.test(params.startTime) ||
        !/^([01]\d|2[0-3]):[0-5]\d$/.test(params.endTime)
      ) {
        throw new ApiError(10001, '开始/结束时间格式应为 HH:mm');
      }
      if (params.endTime <= params.startTime) {
        throw new ApiError(10001, '结束时间必须晚于开始时间，按单个交易日执行');
      }
      if (
        !/^\d{4}-\d{2}-\d{2}$/.test(params.effectiveStartDate) ||
        !/^\d{4}-\d{2}-\d{2}$/.test(params.effectiveEndDate) ||
        params.effectiveEndDate < params.effectiveStartDate
      ) {
        throw new ApiError(10001, '生效日期区间无效');
      }
      if (!['builtin', 'ai', 'hybrid'].includes(params.signalSource)) {
        throw new ApiError(10001, '信号源类型无效');
      }
      const stamp = Date.now();
      orderCounter += 1;
      const instance: T0Instance = {
        instanceId: makeId('T0', orderCounter),
        code: input.code,
        codeName: codeName(input.code),
        acctId: input.acctId,
        status: 'LOADED',
        baseQty: input.baseQty,
        buyQty: 0,
        sellQty: 0,
        netExposure: input.baseQty,
        exposureLimit: params.maxDeviationQty,
        tReturnPpm: 0,
        pnl: '0',
        signalCount: 0,
        forcedCloseAt: params.forcedCloseAt,
        params,
        updatedAt: stamp,
      };
      instances = [instance, ...instances];
      emit(`t0:${instance.instanceId}`, { ...instance });
      return { ...instance };
    },

    async getInstance(instanceId: string): Promise<T0Detail> {
      const instance = instances.find((item) => item.instanceId === instanceId);
      if (!instance) {
        throw new ApiError(20002, 'T0 实例不存在');
      }
      const signalCount = Math.max(instance.signalCount, 0);
      const signals: T0Signal[] = Array.from({ length: Math.min(signalCount, 12) }, (_, i) => ({
        ts: instance.updatedAt - (12 - i) * 300_000,
        side: i % 2 === 0 ? 'buy' : 'sell',
        price: String(PRICE_BASE[instance.code] ?? 1_000_000),
        qty: 100 * ((i % 4) + 1),
      }));
      const exposureSeries = Array.from({ length: 30 }, (_, i) => ({
        ts: instance.updatedAt - (30 - i) * 300_000,
        exposure: instance.baseQty + Math.round(Math.sin(i / 3) * 400),
      }));
      const children = makeChildrenForInstance(instance);
      return { instance: { ...instance }, signals, exposureSeries, children };
    },

    async instanceAction(instanceId: string, action: T0Action) {
      const instance = instances.find((item) => item.instanceId === instanceId);
      if (!instance) {
        throw new ApiError(20002, 'T0 实例不存在');
      }
      if (!canTransitionT0(instance.status, action)) {
        throw new ApiError(40003, '非法状态迁移');
      }
      instance.status = nextT0Status(instance.status, action);
      instance.updatedAt = Date.now();
      emit(`t0:${instance.instanceId}`, { ...instance });
      return { ...instance };
    },

    async listRiskAlerts(date?: string) {
      void date;
      return alerts.map((item) => ({ ...item }));
    },

    async listAuditLogs() {
      return audits.map((item) => ({ ...item }));
    },
  };

  function makeChildrenForInstance(instance: T0Instance) {
    return Array.from({ length: 6 }, (_, i) => ({
      orderId: `${instance.instanceId}-C${i + 1}`,
      clientOrderId: `${instance.instanceId}-Q${i + 1}`,
      parentId: instance.instanceId,
      acctId: instance.acctId,
      bizType: 'spot' as const,
      code: instance.code,
      codeName: instance.codeName,
      side: i % 2 === 0 ? ('buy' as const) : ('sell' as const),
      orderType: 'limit' as const,
      price: String(PRICE_BASE[instance.code] ?? 1_000_000),
      quantity: 100,
      filledQty: i === 5 ? 0 : 100,
      avgPrice: String(PRICE_BASE[instance.code] ?? 1_000_000),
      status: i === 5 ? ('submitted' as const) : ('filled' as const),
      createdAt: instance.updatedAt - (6 - i) * 120_000,
      updatedAt: instance.updatedAt,
    }));
  }

  return {
    api,
    events,
    emit,
    reset() {
      orders = seedOrders(Date.now());
      fills = seedFills(Date.now());
      parents = seedParents(Date.now());
      instances = seedInstances(Date.now());
      alerts = seedAlerts(Date.now());
      audits = seedAudit(Date.now());
      lastQuotes.clear();
    },
    tickQuotes() {
      tick += 1;
      for (const code of WATCHLIST) {
        const previous = makeQuote(code);
        const basePrice = PRICE_BASE[code] ?? 1_000_000;
        const delta = ((tick % 7) - 3) * 1000;
        const last = basePrice + delta;
        const quote: Quote = {
          ...previous,
          last: String(last),
          changePpm: Math.round((delta * 1_000_000) / basePrice),
          bids: previous.bids.map((level, i) => ({
            price: String(last - (i + 1) * 1000),
            qty: level.qty,
          })),
          asks: previous.asks.map((level, i) => ({
            price: String(last + (i + 1) * 1000),
            qty: level.qty,
          })),
          ts: Date.now(),
        };
        lastQuotes.set(code, quote);
        emit(`quote:${code}`, quote);
        emit(
          `quote:${code}`,
          {
            ts: quote.ts,
            price: quote.last,
            qty: 100 * ((tick % 5) + 1),
            side: delta >= 0 ? 'buy' : 'sell',
            synthetic: true,
          },
          'quote.tick',
        );
      }
    },
  };
}
