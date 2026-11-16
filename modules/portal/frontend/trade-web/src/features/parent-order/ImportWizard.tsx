import { useEffect, useState } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { Button, Input, Modal, Steps, Tag, message } from 'antd';
import { api } from '../../api';
import { useBoot } from '../../api/hooks';
import type { BizType, Side } from '../../shared/types';
import { useSessionStore } from '../../stores/session';
import {
  buildErrorReport,
  downloadCsv,
  parseCsv,
  validateRows,
  type ImportRow,
} from './importCsv';

export default function ImportWizard({
  open,
  bizType,
  onClose,
  onImported,
}: {
  open: boolean;
  bizType: BizType;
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
          bizType,
          code: row.code,
          side: row.side as Side,
          marginType:
            bizType === 'margin' ? (row.side === 'buy' ? 'collat_buy' : 'collat_sell') : null,
          targetQty: Number(row.qty),
          benchmark: 'TWAP',
          startTime: '09:30',
          endTime: '14:57',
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

  const errorCount = (rows ?? []).filter((row) => row.errors.length > 0).length;
  const validCount = (rows?.length ?? 0) - errorCount;

  const readFile = (file: File | undefined) => {
    if (!file) {
      return;
    }
    const reader = new FileReader();
    reader.onload = () => setText(String(reader.result ?? ''));
    reader.readAsText(file);
  };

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
          <p className="muted">
            每行 code,side,qty，首行可为表头；方向取 buy / sell。
            {bizType === 'margin' && ' 两融批量导入按担保品买入/卖出处理，其他两融方向请在创建母单中选择。'}
          </p>
          <Input.TextArea
            aria-label="导入 CSV"
            rows={8}
            value={text}
            placeholder="code,side,qty"
            onChange={(event) => setText(event.target.value)}
          />
          <label className="import-file">
            <span className="muted">或上传 CSV 文件</span>
            <input
              type="file"
              accept=".csv,text/csv"
              aria-label="上传 CSV 文件"
              onChange={(event) => readFile(event.target.files?.[0])}
            />
          </label>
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
          <div className="import-summary">
            <span className="muted">通过 {validCount} 行</span>
            {errorCount > 0 && (
              <>
                <span className="muted">跳过 {errorCount} 行错误数据</span>
                <Button
                  size="small"
                  onClick={() =>
                    rows && downloadCsv('import-errors.csv', buildErrorReport(rows))
                  }
                >
                  下载错误报告
                </Button>
              </>
            )}
          </div>
          <div className="modal-actions">
            <Button onClick={() => setStep(0)}>上一步</Button>
            <Button
              type="primary"
              disabled={validCount === 0}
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
