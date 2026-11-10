import { vi } from 'vitest';

export interface FakeOscillator {
  frequency: { value: number };
  start: ReturnType<typeof vi.fn>;
  stop: ReturnType<typeof vi.fn>;
  connect: () => unknown;
}

/** 在 jsdom 中替代 AudioContext，记录每次创建的振荡器便于断言。 */
export function installFakeAudio(): { oscillators: FakeOscillator[] } {
  const oscillators: FakeOscillator[] = [];

  class FakeAudioContext {
    currentTime = 0;
    destination = {};

    createOscillator(): FakeOscillator {
      const osc: FakeOscillator = {
        frequency: { value: 0 },
        start: vi.fn(),
        stop: vi.fn(),
        connect: () => osc,
      };
      oscillators.push(osc);
      return osc;
    }

    createGain() {
      const gain = { gain: { value: 0 }, connect: () => gain };
      return gain;
    }

    close = vi.fn(() => Promise.resolve());
  }

  vi.stubGlobal('AudioContext', FakeAudioContext);
  return { oscillators };
}
