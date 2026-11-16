import { afterEach, describe, expect, test, vi } from 'vitest';
import { playRiskSound } from './sound';
import { installFakeAudio } from '../test/fakeAudio';

afterEach(() => {
  vi.unstubAllGlobals();
});

describe('playRiskSound', () => {
  test('plays a short beep through WebAudio', () => {
    const { oscillators } = installFakeAudio();

    playRiskSound();

    expect(oscillators).toHaveLength(1);
    expect(oscillators[0].frequency.value).toBe(880);
    expect(oscillators[0].start).toHaveBeenCalledTimes(1);
    expect(oscillators[0].stop).toHaveBeenCalledTimes(1);
  });

  test('stays silent when the browser has no AudioContext', () => {
    vi.stubGlobal('AudioContext', undefined);
    expect(() => playRiskSound()).not.toThrow();
  });
});
