export interface ImportRow {
  code: string;
  side: string;
  qty: string;
  errors: string[];
}

export function parseCsv(text: string): ImportRow[] {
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

export function validateRows(rows: ImportRow[], codes: string[]): ImportRow[] {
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

/** 只导出未通过校验的行，供交易员修正后重新导入。 */
export function buildErrorReport(rows: ImportRow[]): string {
  const header = '行,代码,方向,数量,错误';
  const lines = rows.flatMap((row, index) =>
    row.errors.length === 0
      ? []
      : [[index + 1, row.code, row.side, row.qty, row.errors.join('；')].join(',')],
  );
  return [header, ...lines].join('\n');
}

export function downloadCsv(filename: string, content: string): void {
  // 加 BOM，保证 Excel 打开 UTF-8 中文不乱码。
  const blob = new Blob([`﻿${content}`], { type: 'text/csv;charset=utf-8' });
  const url = URL.createObjectURL(blob);
  const anchor = document.createElement('a');
  anchor.href = url;
  anchor.download = filename;
  anchor.click();
  URL.revokeObjectURL(url);
}
