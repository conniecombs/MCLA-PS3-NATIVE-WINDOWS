"""Report a contiguous driving interval from a private MCLA_FRAME_LOG run.

Run this after the process has exited. The log checks detect a missed
Start, dropped guest flips and incomplete runs. Verify the driving scene
with a separate replay with captures before using a new route or save.
"""
from __future__ import annotations

import argparse
import csv
import json
from math import ceil
from pathlib import Path
import re
from statistics import mean, median


def measure(rows, log, first=391, last=790, target=60):
    if first < 2 or first >= last or target <= 0:
        raise ValueError("Expected a positive target and two or more frames after startup")
    if "[RAGE] LoadThread" not in log:
        raise ValueError("No city load recorded, check Start and the profile")
    if not re.search(r"\[host\] Vulkan stopped after \d+ presentations", log):
        raise ValueError("No completed Vulkan shutdown")
    if any(token in log for token in ("[fatal]", "(jump-park)", "LS reset mismatch",
                                       "FIFO resync", "halting the SPU", "[mfc] REJECTED malformed transfer",
                                       "Fragment program key mismatch", "ps3FatalReadError")):
        raise ValueError("A runtime diagnostic invalidated the run, inspect run.log")
    window = [r for r in rows if first-1 <= r["frame"] <= last]
    if [r["frame"] for r in window] != list(range(first-1, last+1)):
        raise ValueError("Incomplete or out-of-order sample")
    for a, b in zip(window, window[1:]):
        if b["request"] != a["request"]+1 or b["draws"] <= 0:
            raise ValueError(f"Skipped, repeated or empty guest frame {b['frame']}")
        if b["interval_us"] <= 0 or abs(b["elapsed_us"]-a["elapsed_us"]-b["interval_us"]) > 1:
            raise ValueError(f"Inconsistent frame clock at {b['frame']}")
    sample=window[1:]
    times=sorted(r["interval_us"] for r in sample)
    n=len(times)
    slow=ceil(n/100)
    ms=lambda q: round(times[ceil(n*q/100)-1]/1000, 3)
    return {
        "first":first, "last":last, "frames":n,
        "fps":round(1e6*n/(window[-1]["elapsed_us"]-window[0]["elapsed_us"]), 2),
        "one_percent_low_fps":round(1e6/mean(times[-slow:]), 2),
        "median_ms":round(median(times)/1000,3), "p95_ms":ms(95), "p99_ms":ms(99),
        "max_ms":ms(100), "budget_ms":round(1000/target,3),
        "over_budget":sum(t > ceil(1e6/target) for t in times),
        "over_two_periods":sum(t > ceil(2e6/target) for t in times),
        "mean_draws":round(mean(r["draws"] for r in sample)),
        **{f"mean_{name}_ms":round(mean(r[name+"_us"] for r in sample)/1000, 3)
           for name in ("fifo","present","idle")},
    }


def read(run, first=391, last=790, target=60):
    log=(run/"run.log").read_text("utf-8",errors="replace")
    with (run/"times.csv").open(newline="", encoding="ascii") as f:
        rows=[{k:int(v) for k,v in row.items()} for row in csv.DictReader(f)]
    return measure(rows,log,first,last,target)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run",type=Path,nargs="+")
    parser.add_argument("--first",type=int,default=391)
    parser.add_argument("--last",type=int,default=790)
    parser.add_argument("--target",type=int,default=60)
    args=parser.parse_args()
    bad=False
    for run in args.run:
        try:
            print(json.dumps(dict(run=run.name, **read(run,args.first,args.last,args.target))))
        except (OSError,ValueError,KeyError,TypeError) as error:
            print(json.dumps(dict(run=run.name,invalid=str(error))))
            bad=True
    return int(bad)


if __name__=="__main__":
    raise SystemExit(main())
