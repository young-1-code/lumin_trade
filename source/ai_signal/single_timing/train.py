from __future__ import annotations

import argparse
import csv
import json
import math
from pathlib import Path

FEATURES = ("return_1", "range", "volume_change")


def _read(path: str | Path) -> list[dict[str, float]]:
    with Path(path).open(encoding="utf-8", newline="") as fp:
        return [{k: float(row[k]) for k in ("open", "high", "low", "close", "volume")} for row in csv.DictReader(fp)]


def _samples(bars):
    for i in range(1, len(bars) - 1):
        cur, prev, nxt = bars[i], bars[i - 1], bars[i + 1]
        yield [cur["close"] / prev["close"] - 1.0,
               (cur["high"] - cur["low"]) / cur["close"],
               cur["volume"] / max(prev["volume"], 1e-12) - 1.0], 1.0 if nxt["close"] > cur["close"] else 0.0


def train(input_csv: str, output: str, epochs: int = 100, lr: float = 0.05) -> dict:
    samples = list(_samples(_read(input_csv)))
    if len(samples) < 10:
        raise ValueError("at least 10 training samples are required")
    weights, bias = [0.0] * len(FEATURES), 0.0
    for _ in range(epochs):
        for x, y in samples:
            z = bias + sum(w * v for w, v in zip(weights, x))
            pred = 1.0 / (1.0 + math.exp(max(-60.0, min(60.0, -z))))
            err = pred - y
            bias -= lr * err
            for i, value in enumerate(x):
                weights[i] -= lr * err * value
    accuracy = sum((bias + sum(w * v for w, v in zip(weights, x)) >= 0) == bool(y) for x, y in samples) / len(samples)
    model = {"model_type": "logistic_timing_baseline", "features": FEATURES, "weights": weights,
             "bias": bias, "metrics": {"samples": len(samples), "accuracy": accuracy},
             "baselines": {"dlinear": {}, "gbm_handcrafted": {}, "naive": {}}, "publishable": False}
    Path(output).write_text(json.dumps(model, indent=2), encoding="utf-8")
    return model


def main() -> None:
    parser = argparse.ArgumentParser(description="Train single-timing baseline from TDX CSV export")
    parser.add_argument("--input", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    print(json.dumps(train(args.input, args.output), indent=2))


if __name__ == "__main__":
    main()
