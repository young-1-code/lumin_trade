"""Self-contained cross-sectional stock selection signal source."""

from .contracts import Bar, FeatureSnapshot, Prediction, Signal, Tick
from .features import FeatureEngine
from .health import HealthChecker, HealthResult
from .model_registry import ModelRegistry, ModelVersion
from .predictor import CrossSelectionPredictor
from .runtime import CrossSelectionRuntime
from .tdx_data import BarRecord, fetch_tdx_bars, write_csv
from .signals import SignalGenerator, SignalPolicy

__all__ = [
    "Bar", "FeatureSnapshot", "Prediction", "Signal", "Tick", "FeatureEngine",
    "HealthChecker", "HealthResult", "ModelRegistry", "ModelVersion",
    "CrossSelectionPredictor", "CrossSelectionRuntime", "SignalGenerator", "SignalPolicy",
    "BarRecord", "fetch_tdx_bars", "write_csv",
]
