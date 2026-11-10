import type { AlertLevel, RiskEvent } from '../../shared/types';

/** BFF 下行 `risk.blocked` 的原始负载（文档 §5.3 / 风控 §8.2）。 */
export interface RiskEventPayload {
  eventId?: string;
  alertId?: string;
  action?: string;
  level?: string;
  rule?: string;
  code?: number;
  message?: string;
  ts?: number;
  detail?: Record<string, string>;
}

const LEVELS: AlertLevel[] = ['D0', 'D1', 'D2', 'D5'];

function normalizeLevel(payload: RiskEventPayload): AlertLevel {
  const raw = payload.action ?? payload.level;
  return LEVELS.includes(raw as AlertLevel) ? (raw as AlertLevel) : 'D1';
}

/**
 * 把 WS 负载收敛成 UI 可直接消费的事件：
 * id 缺失时用 rule+时间戳去重，等级缺失时按 D1（当笔拦截）呈现。
 */
export function toRiskEvent(payload: RiskEventPayload, fallbackTs: number): RiskEvent {
  const rule = payload.rule ?? 'UNKNOWN';
  const ts = payload.ts ?? fallbackTs;
  const message =
    payload.message ??
    payload.detail?.text ??
    payload.detail?.message ??
    `风控规则 ${rule} 触发`;

  return {
    eventId: payload.eventId ?? payload.alertId ?? `${rule}-${ts}`,
    level: normalizeLevel(payload),
    rule,
    ...(payload.code !== undefined ? { code: payload.code } : {}),
    message,
    ts,
    ...(payload.detail ? { detail: payload.detail } : {}),
  };
}
