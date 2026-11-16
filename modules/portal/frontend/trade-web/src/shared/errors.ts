import type { ErrorCategory } from './types';

const CATEGORY_TITLE: Record<ErrorCategory, string> = {
  param: '参数错误',
  counterparty: '柜台拒绝',
  risk: '风控拦截',
  permission: '权限不足',
  system: '系统异常',
};

const RISK_GATES: Record<number, string> = {
  31: '资金闸',
  32: '价格闸',
  33: '数量闸',
  34: '频率闸',
  35: '名单闸',
  36: '级联闸',
  37: '盘中监控',
  38: '预占额度',
  39: '急停/禁开仓',
};

const COMM_DETAIL: Record<number, string> = {
  51001: '通道不可用',
  51002: '通道超时',
  51003: '帧校验失败',
  51004: '版本不兼容',
  51005: '序列空洞',
  51006: '订阅非法',
};

const FALLBACK_DETAIL: Record<ErrorCategory, string> = {
  param: '请求参数或前置条件不满足',
  counterparty: '柜台拒绝了本次委托',
  risk: '本次操作触发风控拦截',
  permission: '当前账号无此操作权限',
  system: '系统暂时不可用，请稍后重试',
};

// 40003 属于 4xxxx 段，但语义是非法状态迁移（例如撤已撤单），不是权限问题。
const TITLE_OVERRIDES: Record<number, string> = {
  40003: '操作不允许',
};

export function categorizeError(code: number): ErrorCategory {
  switch (Math.floor(code / 10_000)) {
    case 1:
      return 'param';
    case 2:
      return 'counterparty';
    case 3:
      return 'risk';
    case 4:
      return 'permission';
    default:
      return 'system';
  }
}

export function riskGateName(code: number): string | null {
  // 3xxxx 内部按「闸门段」细分：31001 → 31（资金闸）
  return RISK_GATES[Math.floor(code / 1_000)] ?? null;
}

export function describeError(
  code: number,
  message?: string,
): { title: string; detail: string } {
  const category = categorizeError(code);
  const comm = COMM_DETAIL[code];
  return {
    title: TITLE_OVERRIDES[code] ?? CATEGORY_TITLE[category],
    detail: message ?? (comm ? `通信层：${comm}（${code}）` : FALLBACK_DETAIL[category]),
  };
}
