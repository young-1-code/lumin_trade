# AI signal source MVP

This package implements the architecture baseline in `docs/specs/architecture/AI模型信号源架构设计.md`.

The two model families are isolated:

- `cross_selection/`: LightGBM-style cross-sectional stock selection, driven every five minutes;
- `single_timing/`: TCN-style single-symbol timing, driven by ticks and one-minute bars.

Each directory owns its contracts, feature engine, signal policy, model registry, health check,
predictor boundary and runtime. They have no runtime imports from each other.

The runtime does not access account or trading data. It only accepts market ticks and emits `Signal` objects.
