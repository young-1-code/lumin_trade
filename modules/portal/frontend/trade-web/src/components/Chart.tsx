import { useEffect, useRef } from 'react';
import * as echarts from 'echarts';
import type { EChartsOption } from 'echarts';

export interface ChartProps {
  option: EChartsOption;
  height?: number;
  testId?: string;
}

/** ECharts 薄封装：SVG renderer（可测、无 canvas 依赖），随容器尺寸自适应。 */
export default function Chart({ option, height = 240, testId }: ChartProps) {
  const containerRef = useRef<HTMLDivElement>(null);
  const chartRef = useRef<echarts.ECharts | null>(null);

  useEffect(() => {
    const element = containerRef.current;
    if (!element) {
      return;
    }
    // jsdom 下 clientWidth 为 0，给一个兜底宽度，避免 ECharts 报「无法获取宽高」。
    const chart = echarts.init(element, undefined, {
      renderer: 'svg',
      width: element.clientWidth || 600,
      height,
    });
    chartRef.current = chart;
    const observer = new ResizeObserver(() => chart.resize());
    observer.observe(element);
    return () => {
      observer.disconnect();
      chart.dispose();
      chartRef.current = null;
    };
  }, [height]);

  useEffect(() => {
    chartRef.current?.setOption(option, true);
  }, [option]);

  return (
    <div
      ref={containerRef}
      className="chart"
      data-testid={testId}
      style={{ height }}
    />
  );
}
