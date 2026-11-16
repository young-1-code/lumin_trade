import '@testing-library/jest-dom/vitest';
import { afterEach, vi } from 'vitest';
import { cleanup } from '@testing-library/react';

afterEach(() => {
  cleanup();
});

class ResizeObserverStub {
  observe() {}
  unobserve() {}
  disconnect() {}
}
globalThis.ResizeObserver = ResizeObserverStub as unknown as typeof ResizeObserver;

// 用普通函数而不是 vi.fn()：vitest 的 restoreMocks 会在每个用例前清掉 mock 实现，
// antd 的响应式断点会在渲染期调用 matchMedia，被清掉后会拿到 undefined。
function createMatchMedia(query: string): MediaQueryList {
  return {
    matches: false,
    media: query,
    onchange: null,
    addListener: () => {},
    removeListener: () => {},
    addEventListener: () => {},
    removeEventListener: () => {},
    dispatchEvent: () => false,
  } as unknown as MediaQueryList;
}

Object.defineProperty(window, 'matchMedia', {
  writable: true,
  configurable: true,
  value: createMatchMedia,
});

// Node 22 exposes an experimental global localStorage object that has no
// methods unless a --localstorage-file is supplied. Use jsdom's implementation
// (or a small in-memory fallback) so Zustand persistence behaves like it does
// in the browser.
function createMemoryStorage(): Storage {
  const values = new Map<string, string>();
  return {
    get length() {
      return values.size;
    },
    clear: () => values.clear(),
    getItem: (key) => values.get(key) ?? null,
    key: (index) => [...values.keys()][index] ?? null,
    removeItem: (key) => values.delete(key),
    setItem: (key, value) => values.set(key, String(value)),
  };
}

const browserStorage =
  typeof window.localStorage?.setItem === 'function'
    ? window.localStorage
    : createMemoryStorage();
Object.defineProperty(globalThis, 'localStorage', {
  configurable: true,
  value: browserStorage,
});
Object.defineProperty(window, 'localStorage', {
  configurable: true,
  value: browserStorage,
});

if (!Element.prototype.scrollIntoView) {
  Element.prototype.scrollIntoView = vi.fn();
}

// jsdom 不支持伪元素样式查询，rc-util 计算滚动条宽度时传入 '::-webkit-scrollbar'
// 会打印 "Not implemented"。忽略伪元素参数即可消除噪音。
const nativeGetComputedStyle = window.getComputedStyle.bind(window);
window.getComputedStyle = ((element: Element) =>
  nativeGetComputedStyle(element)) as typeof window.getComputedStyle;

// ECharts 的 SVG renderer 仍会用 canvas.measureText 量文字；jsdom 没有 canvas 实现。
const measureContext = {
  font: '',
  measureText: (text: string) => ({ width: text.length * 7 }),
} as unknown as CanvasRenderingContext2D;

function getContext(this: HTMLCanvasElement, contextId: string) {
  return contextId === '2d' ? measureContext : null;
}

HTMLCanvasElement.prototype.getContext =
  getContext as unknown as typeof HTMLCanvasElement.prototype.getContext;
