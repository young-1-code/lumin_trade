"""Self-contained single-symbol timing signal source."""

from .contracts import Bar, FeatureSnapshot, Prediction, Signal, Tick
from .features import FeatureEngine
from .health import HealthChecker, HealthResult
from .model_registry import ModelRegistry, ModelVersion
from .predictor import SingleTimingPredictor
from .runtime import SingleTimingRuntime
from .tdx_data import BarRecord, fetch_tdx_bars, write_csv
from .signals import SignalGenerator, SignalPolicy

__all__ = [
    "Bar", "FeatureSnapshot", "Prediction", "Signal", "Tick", "FeatureEngine",
    "HealthChecker", "HealthResult", "ModelRegistry", "ModelVersion",
    "SingleTimingPredictor", "SingleTimingRuntime", "SignalGenerator", "SignalPolicy",
    "BarRecord", "fetch_tdx_bars", "write_csv",
]
