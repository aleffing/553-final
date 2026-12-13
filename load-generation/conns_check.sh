#!/usr/bin/env bash
# Picks the connection count by measurement. For each count in COUNTS it runs /ping on one board
# at a light load (20 req/s) and near the board's limit (HIGH req/s), TRIALS times each (curve.sh,
# fixed loads), then compares:
#   - socket errors and slots used: the count must fit in the ESP's 10 connection slots
#   - throughput and p99 near the limit: if they agree across counts, the client (wrk2) is not the
#     bottleneck at any of them, so the choice doesn't affect the results
# Run inside WSL:  ./conns_check.sh     (~11 min with the defaults)
# Options (env vars):  COUNTS="4 6 8"  HIGH=300  TRIALS=3  DUR=30s  NODE=1
set -uo pipefail
cd "$(dirname "$0")"
. ./lib.sh

COUNTS=${COUNTS:-"4 6 8"}; HIGH=${HIGH:-300}; TRIALS=${TRIALS:-3}; DUR=${DUR:-30s}; NODE=${NODE:-1}
DIRS=()
for c in $COUNTS; do
  printf '\n\033[1m=================== %s connections ===================\033[0m\n' "$c"
  before=$(ls -d ../results/curve-ping-n1-direct-exp-* 2>/dev/null | sort | tail -1)
  CONNS=$c NODES=$NODE WORKLOAD=ping RATES="20 $HIGH" TRIALS=$TRIALS DUR=$DUR ./curve.sh ||
    die "curve.sh failed for $c connections"
  after=$(ls -d ../results/curve-ping-n1-direct-exp-* 2>/dev/null | sort | tail -1)
  [[ -n $after && $after != "$before" ]] || die "no results folder for $c connections"
  DIRS+=("$c=$after")
done

printf '\n\033[1m=================== comparison ===================\033[0m\n'
HIGH=$HIGH python3 - "${DIRS[@]}" <<'EOF'
import csv, json, os, sys
from pathlib import Path
high = int(os.environ["HIGH"])
rows = []
for arg in sys.argv[1:]:
    conns, d = arg.split("=", 1)
    d = Path(d)
    pts = {int(r["rate"]): r for r in csv.DictReader(open(d / "curve.csv"))}
    slots = {}  # most connections the board saw opened in one run, per load
    for f in d.glob("R*/t*.node*.stats.json"):
        try:
            slots[int(f.parent.name[1:])] = max(slots.get(int(f.parent.name[1:]), 0),
                                                json.loads(f.read_text())["conns_total"])
        except (ValueError, KeyError):
            pass
    lo, hi = pts.get(20, {}), pts.get(high, {})
    num = lambda r, k: float(r[k]) if r.get(k) not in (None, "", "None") else None
    rows.append((int(conns), num(lo, "sockerr"), slots.get(20), num(lo, "p99_mean"),
                 num(hi, "sockerr"), slots.get(high), num(hi, "thr_mean"), num(hi, "p99_mean"),
                 num(hi, "p99_std"), d.name))
f = lambda x, s="{:.1f}": "-" if x is None else s.format(x)
print(f"{'conns':>5} | {'20 req/s: sockerr':>17} {'slots':>5} {'p99 ms':>8} | "
      f"{f'{high} req/s: sockerr':>18} {'slots':>5} {'thr':>7} {'p99 ms':>9} {'+-':>7}")
for c, se1, sl1, p1, se2, sl2, thr, p99, sd, name in sorted(rows):
    print(f"{c:>5} | {f(se1, '{:.0f}'):>17} {f(sl1, '{}'):>5} {f(p1):>8} | "
          f"{f(se2, '{:.0f}'):>18} {f(sl2, '{}'):>5} {f(thr):>7} {f(p99):>9} {f(sd):>7}")
clean = [r[0] for r in rows if r[1] == 0 and r[4] == 0]
print(f"\nlargest count with no socket errors: {max(clean) if clean else 'none'}")
print("slots = most connections the board saw opened in one run (wrk2's + the script's); the ESP keeps 10.")
print(f"If throughput and p99 at {high} req/s agree across the clean counts (within the +- noise), the client")
print("is not the bottleneck at any of them: use the largest clean count, and the choice doesn't bias results.")
for r in sorted(rows):
    print(f"  {r[0]} connections: ../results/{r[9]}")
EOF
