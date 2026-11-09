import { useEffect, useState } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { Button, Input, Modal, Steps, Tag, message } from 'antd';
import { api } from '../../api';
import { useBoot } from '../../api/hooks';
import type { Side } from '../../shared/types';
import { useSessionStore } from '../../stores/session';

interface ImportRow {
  code: string;
  side: string;
  qty: string;
  errors: string[];
}

function parseCsv(text: string): ImportRow[] {
  const lines = text
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean);
  const body = lines[0]?.toLowerCase().startsWith('code') ? lines.slice(1) : lines;
  return body.map((line) => {
    const [code = '', side = '', qty = ''] = line.split(',').map((cell) => cell.trim());
    return { code, side, qty, errors: [] };
  });
}

function validateRows(rows: ImportRow[], codes: string[]): ImportRow[] {
  return rows.map((row) => {
    const errors: string[] = [];
    if (!codes.includes(row.code)) {
      errors.push('代码无效');
    }
    if (row.side !== 'buy' && row.side !== 'sell') {
      errors.push('方向无效');
    }
    const qty = Number(row.qty);
    if (!Number.isInteger(qty) || qty <= 0) {
      errors.push('数量无效');
    }
    return { ...row, errors };
  });
}

export default function ImportWizard({
  open,
  onClose,
  onImported,
}: {
  open: boolean;
  onClose(): void;
  onImported(): void;
}) {
  const queryClient = useQueryClient();
  const acctId = useSessionStore((state) => state.acctId);
  const { data: boot } = useBoot();
  const codes = (boot?.codes ?? []).map((item) => item.code);
  const [text, setText] = useState('');
  const [rows, setRows] = useState<ImportRow[] | null>(null);
  const [step, setStep] = useState(0);
  const [submitting, setSubmitting] = useState(false);

  useEffect(() => {
    if (!open) {
      setText('');
      setRows(null);
      setStep(0);
      setSubmitting(false);
    }
  }, [open]);

  const commit = async () => {
    if (!acctId || !rows) {
      return;
    }
    const valid = rows.filter((row) => row.errors.length === 0);
    if (valid.length === 0) {
      return;
    }
    setSubmitting(true);
    let failed = 0;
    for (const [index, row] of valid.entries()) {
      try {
        await api.createParent({
          name: `导入-${row.code}-${index + 1}`,
          acctId,
          bizType: 'spot',
          code: row.code,
          side: row.side as Side,
          targetQty: Number(row.qty),
          benchmark: 'TWAP',
          startTime: '09:30',
          endTime: '14:30',
          priceLimit: '',
        });
      } catch {
        failed += 1;
      }
    }
    setSubmitting(false);
    if (failed > 0) {
      message.warning(`${failed} 条母单创建失败`);
    } else {
      message.success(`已创建 ${valid.length} 条母单`);
    }
    await queryClient.invalidateQueries({ queryKey: ['parents'] });
    onImported();
    onClose();
  };

  const hasErrors = (rows ?? []).some((row) => row.errors.length > 0);

  return (
    <Modal
      open={open}
      title="批量导入母单"
      onCancel={onClose}
      footer={null}
      width={720}
      destroyOnHidden
    >
      <Steps
        current={step}
        size="small"
        items={[{ title: '粘贴' }, { title: '校验' }, { title: '提交' }]}
      />

      {step === 0 && (
        <div className="import-step">
          <p className="muted">每行 code,side,qty，首行可为表头；方向取 buy / sell。</p>
          <Input.TextArea
            aria-label="导入 CSV"
            rows={8}
            value={text}
            placeholder="code,side,qty"
            onChange={(event) => setText(event.target.value)}
          />
          <div className="modal-actions">
            <Button onClick={onClose}>取消</Button>
            <Button
              type="primary"
              onClick={() => {
                setRows(validateRows(parseCsv(text), codes));
                setStep(1);
              }}
            >
              校验
            </Button>
          </div>
        </div>
      )}

      {step === 1 && rows && (
        <div className="import-step">
          <table className="import-table">
            <thead>
              <tr>
                <th>行</th>
                <th>代码</th>
                <th>方向</th>
                <th>数量</th>
                <th>校验</th>
              </tr>
            </thead>
            <tbody>
              {rows.map((row, index) => (
                <tr key={index} className={row.errors.length > 0 ? 'import-row-error' : ''}>
                  <td>{index + 1}</td>
                  <td>{row.code || '（空）'}</td>
                  <td>{row.side || '（空）'}</td>
                  <td>{row.qty || '（空）'}</td>
                  <td>
                    {row.errors.length === 0 ? (
                      <Tag color="success">通过</Tag>
                    ) : (
                      row.errors.map((error) => (
                        <Tag key={error} color="error">
                          {error}
                        </Tag>
                      ))
                    )}
                  </td>
                </tr>
              ))}
            </tbody>
          </table>
          <div className="modal-actions">
            <Button onClick={() => setStep(0)}>上一步</Button>
            <Button
              type="primary"
              disabled={hasErrors || rows.length === 0}
              loading={submitting}
              onClick={() => void commit()}
            >
              提交
            </Button>
          </div>
        </div>
      )}
    </Modal>
  );
}
