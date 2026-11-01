"""Market-data adapters. AI training and inference do not depend on a provider."""
from .tdx import BarRecord, fetch_tdx_bars, write_csv
__all__ = ["BarRecord", "fetch_tdx_bars", "write_csv"]
