import { useEffect, useRef, useState } from 'react';
import { Alert, Modal } from 'antd';
import { playRiskSound } from '../../shared/sound';
import type { AlertLevel, RiskEvent } from '../../shared/types';
import { useUiStore } from '../../stores/ui';

const LEVEL_LABEL: Record<AlertLevel, string> = {
  D0: '纯告警',
  D1: '当笔拦截',
  D2: '级联终止',
  D5: '全局急停',
};

const TOAST_MS = 5_000;

function isHigh(level: AlertLevel): boolean {
  return level === 'D2' || level === 'D5';
}

/**
 * 风控事件分级呈现（文档 §5.3）：
 * D2/D5 弹窗 + 全站横幅，D1 toast，D0 不打扰（仅消息中心留痕）。
 */
export default function RiskAlertLayer() {
  const events = useUiStore((state) => state.riskEvents);
  const ack = useUiStore((state) => state.ackRiskEvent);
  const seen = useRef(new Set<string>());
  const timers = useRef<number[]>([]);
  const [toasts, setToasts] = useState<RiskEvent[]>([]);
  const [modalEvent, setModalEvent] = useState<RiskEvent | null>(null);

  const removeToast = (eventId: string) => {
    setToasts((list) => list.filter((item) => item.eventId !== eventId));
  };

  const ackEvent = (eventId: string) => {
    ack(eventId);
    removeToast(eventId);
    setModalEvent((current) => (current?.eventId === eventId ? null : current));
  };

  useEffect(() => {
    const fresh = events.filter((event) => !seen.current.has(event.eventId));
    if (fresh.length === 0) {
      return;
    }

    // 一批新告警只响一声，避免级联事件叠成噪音；声音是否启用读当前设置。
    if (useUiStore.getState().prefs.soundEnabled) {
      playRiskSound();
    }

    for (const event of fresh) {
      seen.current.add(event.eventId);
      if (event.level === 'D1') {
        setToasts((list) => [...list, event]);
        const timer = window.setTimeout(() => {
          removeToast(event.eventId);
          ack(event.eventId);
        }, TOAST_MS);
        timers.current.push(timer);
      } else if (isHigh(event.level)) {
        setModalEvent((current) => current ?? event);
      }
      // D0：静默，由消息中心聚合。
    }
  }, [events, ack]);

  useEffect(() => {
    const pending = timers.current;
    return () => {
      for (const timer of pending) {
        window.clearTimeout(timer);
      }
    };
  }, []);

  const highs = events.filter((event) => isHigh(event.level));
  const banner = highs.length > 0 ? highs[highs.length - 1] : null;

  const dismissModal = () => {
    if (!modalEvent) {
      return;
    }
    ackEvent(modalEvent.eventId);
    const next = useUiStore
      .getState()
      .riskEvents.find((event) => isHigh(event.level));
    setModalEvent(next ?? null);
  };

  return (
    <>
      {banner && (
        <div className="risk-banner" data-testid="risk-banner">
          <Alert
            banner
            showIcon
            closable
            type={banner.level === 'D5' ? 'error' : 'warning'}
            message={`${LEVEL_LABEL[banner.level]}：${banner.message}`}
            description={`规则 ${banner.rule}${banner.code !== undefined ? ` · 错误码 ${banner.code}` : ''}`}
            onClose={() => ackEvent(banner.eventId)}
          />
        </div>
      )}

      <div className="risk-toasts" aria-live="assertive">
        {toasts.map((toast) => (
          <div className="risk-toast" data-testid="risk-toast" key={toast.eventId}>
            <Alert
              showIcon
              closable
              type="warning"
              message={`风控拦截（${LEVEL_LABEL[toast.level]}）：${toast.message}`}
              onClose={() => ackEvent(toast.eventId)}
            />
          </div>
        ))}
      </div>

      <Modal
        open={modalEvent !== null}
        title={modalEvent ? `风控${LEVEL_LABEL[modalEvent.level]}` : '风控告警'}
        okText="知道了"
        cancelButtonProps={{ style: { display: 'none' } }}
        maskClosable={false}
        onOk={dismissModal}
        onCancel={dismissModal}
      >
        {modalEvent && (
          <div data-testid="risk-modal">
            <p className="risk-modal-message">{modalEvent.message}</p>
            <p className="risk-modal-meta">
              规则 {modalEvent.rule}
              {modalEvent.code !== undefined ? ` · 错误码 ${modalEvent.code}` : ''}
            </p>
          </div>
        )}
      </Modal>
    </>
  );
}
