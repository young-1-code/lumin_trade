# lumin-web

lumin 交易终端前端（React 18 + TypeScript + Vite）。设计依据：`product/web交易终端设计.md`。

## 开发

```bash
cd lumin-web
npm install
npm run dev        # http://localhost:5173
npm test           # Vitest 全量
npm run build      # 类型检查 + 生产构建
```

## 后端模式

默认 `VITE_API_MODE=mock`，使用内存 Mock（REST + WS）演示全部页面；BFF 就绪后设为 `real` 并配置 `VITE_API_BASE` / `VITE_WS_URL`。
