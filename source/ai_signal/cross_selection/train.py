from __future__ import annotations

import argparse
import csv
import json
import math
from collections import defaultdict
from pathlib import Path

FEATURES = ("return_1", "range", "volume_change")


def _read(path: str | Path) -> dict[str, list[dict[str, float]]]:
    groups: dict[str, list[dict[str, float]]] = defaultdict(list)
    with Path(path).open(encoding="utf-8", newline="") as fp:
        for row in csv.DictReader(fp):
            groups[row["code"]].append({k: float(row[k]) for k in ("open", "high", "low", "close", "volume")})
    return groups


def _samples(groups):
    for code, bars in groups.items():
        for i in range(1, len(bars) - 1):
            cur, prev, nxt = bars[i], bars[i - 1], bars[i + 1]
            x = [cur["close"] / prev["close"] - 1.0,
                 (cur["high"] - cur["low"]) / cur["close"],
                 cur["volume"] / max(prev["volume"], 1e-12) - 1.0]
            y = nxt["close"] / cur["close"] - 1.0
            yield code, x, y


def train(input_csv: str, output: str, epochs: int = 100, lr: float = 0.05) -> dict:
    samples = list(_samples(_read(input_csv)))
    if len(samples) < 10:
        raise ValueError("at least 10 training samples are required")
    weights = [0.0] * len(FEATURES)
    bias = 0.0
    for _ in range(epochs):
        for _, x, y in samples:
            pred = bias + sum(w * v for w, v in zip(weights, x))
            err = pred - y
            bias -= lr * err
            for i, value in enumerate(x):
                weights[i] -= lr * err * value
    mse = sum((bias + sum(w * v for w, v in zip(weights, x)) - y) ** 2 for _, x, y in samples) / len(samples)
    model = {"model_type": "linear_cross_baseline", "features": FEATURES, "weights": weights,
             "bias": bias, "metrics": {"samples": len(samples), "mse": mse},
             "baselines": {"dlinear": {}, "gbm_handcrafted": {}, "naive": {}}, "publishable": False}
    Path(output).write_text(json.dumps(model, indent=2), encoding="utf-8")
    return model


def main() -> None:
    parser = argparse.ArgumentParser(description="Train cross-selection baseline from TDX CSV export")
    parser.add_argument("--input", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    print(json.dumps(train(args.input, args.output), indent=2))


if __name__ == "__main__":
    main()
