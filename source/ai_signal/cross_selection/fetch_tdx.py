from __future__ import annotations

import argparse
from .tdx_data import fetch_tdx_bars, write_csv

parser = argparse.ArgumentParser(description="Fetch TDX bars for cross-selection training")
parser.add_argument("--codes", nargs="+", required=True)
parser.add_argument("--output", required=True)
parser.add_argument("--count", type=int, default=800)
parser.add_argument("--host", default="119.147.212.81")
parser.add_argument("--port", type=int, default=7709)
args = parser.parse_args()
write_csv(fetch_tdx_bars(args.codes, count=args.count, host=args.host, port=args.port), args.output)
