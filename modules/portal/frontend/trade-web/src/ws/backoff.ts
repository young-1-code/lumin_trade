const BASE_MS = 500;
const CAP_MS = 3_000;

/** 指数退避：500ms 起，翻倍封顶 3s（文档 §5.5 重连 ≤3s）。 */
export function nextBackoff(attempt: number): number {
  return Math.min(CAP_MS, BASE_MS * 2 ** Math.max(0, attempt));
}
