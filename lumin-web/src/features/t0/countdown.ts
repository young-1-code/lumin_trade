/** 距当日强平截止时间的毫秒数；已过（或正好到点）返回 0。 */
export function msUntilForcedClose(now: Date, closeTime = '14:50'): number {
  const [hours, minutes] = closeTime.split(':').map(Number);
  const close = new Date(now.getTime());
  close.setHours(hours, minutes, 0, 0);
  const diff = close.getTime() - now.getTime();
  return diff > 0 ? diff : 0;
}

export function formatCountdown(ms: number): string {
  const total = Math.max(0, Math.floor(ms / 1000));
  const hours = Math.floor(total / 3600);
  const minutes = Math.floor((total % 3600) / 60);
  const seconds = total % 60;
  return [hours, minutes, seconds]
    .map((value) => String(value).padStart(2, '0'))
    .join(':');
}
