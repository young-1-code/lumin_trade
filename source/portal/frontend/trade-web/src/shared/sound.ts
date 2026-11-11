/** 风控告警提示音：短促 880Hz 蜂鸣；音频不可用时静默降级。 */
export function playRiskSound(): void {
  if (typeof window === 'undefined' || typeof window.AudioContext === 'undefined') {
    return;
  }
  try {
    const context = new window.AudioContext();
    const oscillator = context.createOscillator();
    const gain = context.createGain();
    oscillator.frequency.value = 880;
    gain.gain.value = 0.08;
    oscillator.connect(gain);
    gain.connect(context.destination);
    oscillator.start();
    oscillator.stop(context.currentTime + 0.15);
    oscillator.onended = () => {
      void context.close();
    };
  } catch {
    // 浏览器限制自动播放时不影响告警呈现。
  }
}
