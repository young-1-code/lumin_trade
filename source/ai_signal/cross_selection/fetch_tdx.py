from __future__ import annotations

import argparse
from .tdx_data import fetch_tdx_bars, write_csv

parser = argparse.ArgumentParser(description="Fetch TDX bars for cross-selection training")
parser.add_argument("--codes", nargs="+", required=True)
parser.add_argument("--output", required=True)
parser.add_argument("--count", type=int, default=800)
args = parser.parse_args()
write_csv(fetch_tdx_bars(args.codes, count=args.count), args.output)
