from __future__ import annotations

import json
from dataclasses import dataclass
from pathlib import Path
from typing import Any


@dataclass(frozen=True, slots=True)
class ModelVersion:
    family: str
    version: str
    path: Path
    config: dict[str, Any]
    metrics: dict[str, Any]


class ModelRegistry:
    """Filesystem registry with publication gate and atomic active-version switch."""

    def __init__(self, root: str | Path) -> None:
        self.root = Path(root)
        self._active: dict[str, ModelVersion] = {}

    def load(self, family: str, version: str) -> ModelVersion:
        path = self.root / family / version
        if not path.is_dir():
            raise FileNotFoundError(path)
        config = self._read_json(path / "config.json", path / "config.yaml")
        metrics = self._read_json(path / "metrics.json")
        model_files = list(path.glob("model.*"))
        if not model_files:
            raise FileNotFoundError(f"model file missing in {path}")
        return ModelVersion(family, version, path, config, metrics)

    def validate_for_publish(self, model: ModelVersion) -> None:
        baselines = model.metrics.get("baselines")
        if not isinstance(baselines, dict) or not {"dlinear", "gbm_handcrafted", "naive"}.issubset(baselines):
            raise ValueError("metrics.json must include dlinear, gbm_handcrafted and naive baselines")
        if model.metrics.get("publishable") is not True:
            raise ValueError("model is not marked publishable")

    def publish(self, family: str, version: str) -> ModelVersion:
        model = self.load(family, version)
        self.validate_for_publish(model)
        self._active[family] = model
        return model

    def active(self, family: str) -> ModelVersion | None:
        return self._active.get(family)

    @staticmethod
    def _read_json(*paths: Path) -> dict[str, Any]:
        for path in paths:
            if not path.exists():
                continue
            raw = path.read_text(encoding="utf-8")
            if path.suffix == ".json":
                return json.loads(raw)
            # Keep the registry dependency-free. YAML files emitted by the
            # training pipeline may use the simple ``key: scalar`` subset.
            result: dict[str, Any] = {}
            for line in raw.splitlines():
                line = line.strip()
                if not line or line.startswith("#") or ":" not in line:
                    continue
                key, value = (part.strip() for part in line.split(":", 1))
                if value.lower() in {"true", "false"}:
                    result[key] = value.lower() == "true"
                else:
                    try:
                        result[key] = float(value) if "." in value else int(value)
                    except ValueError:
                        result[key] = value.strip('"\'')
            return result
        return {}
