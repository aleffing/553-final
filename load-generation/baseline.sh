#!/usr/bin/env bash
# Single-node baseline: hop overhead, unloaded per-endpoint latency, /ping load sweep.
# Run inside WSL:   ./baseline.sh
# Options (env vars):  NODE=1  DUR=30s  RATES="50 100 200 400 800"  LOW_RATE=20  CONNS=4
#                      HOP=full|quick|none  HOP_N=200  ICMP_N=30 (full) / 10 (quick)
#   HOP=full: paths A (Windows->ESP), B (Windows->forward), C (WSL->forward), D (ICMP)
#   HOP=quick: A + D only;  HOP=none: skip the hop tests
# CONNS: the ESP keeps at most 10 connections; 4 is the count measured free of socket errors (conns_check.sh).
# Quick dry run:       DUR=5s RATES="50 100" HOP_N=50 ICMP_N=5 ./baseline.sh
set -uo pipefail
cd "$(dirname "$0")"
. ./lib.sh

NODE=${NODE:-1}; DUR=${DUR:-30s}; RATES=${RATES:-"50 100 200 400 800"}; LOW_RATE=${LOW_RATE:-20}
CONNS=${CONNS:-4}; HOP=${HOP:-full}; HOP_N=${HOP_N:-200}
case $HOP in full) ICMP_N=${ICMP_N:-30}; HOP_STAGES=4 ;; quick) ICMP_N=${ICMP_N:-10}; HOP_STAGES=2 ;;
             none) ICMP_N=0; HOP_STAGES=0 ;; *) die "HOP must be full, quick or none" ;; esac
ESP=$(fwd "$NODE")            # port forward (esp-forward.ps1)
DIRECT=$(direct_ip "$NODE")   # the ESP's static IP, reachable from Windows only
WRK=(./wrk2/wrk -D exp -t 2 -c "$CONNS" -L)
DUR_S=${DUR%s}
OUT=../results/baseline-$(date +%Y%m%d-%H%M%S)

ENDPOINTS=(ping static cpu200 detail review reservation)
read -ra RATE_LIST <<< "$RATES"
TOTAL=$((HOP_STAGES + 1 + ${#ENDPOINTS[@]} + ${#RATE_LIST[@]})); STAGE=0

hop_curl() {  # hop_curl <curl binary> <null device> <url> <outfile>
  local args=() i
  for ((i = 0; i < HOP_N; i++)); do args+=(-o "$2" "$3"); done
  # per-request limits, so a dropped ESP fails fast instead of hanging
  "$1" -s --connect-timeout 3 --max-time 5 -w '%{time_total}\n' "${args[@]}" > "$4" 2>/dev/null &
  wait_bar $! "$HOP_N" req "cat '$4' 2>/dev/null | wc -l" || echo "  curl exited non-zero (see $4)"
}

wrk_run() {  # wrk_run <outfile base> <rate> <wrk args...>  -> <base>.txt, <base>.stats.json
  local base=$1 rate=$2; shift 2
  wait_recovered "$NODE"
  reset_stats "$NODE"
  run_wrk "$base.txt" "${WRK[@]}" -d "$DUR" -R "$rate" "$@"
  fetch_stats "$NODE" "$base.stats.json"
  sleep 2  # let queues drain before the next run
}

# ---------------------------------------------------------------- preflight
printf '\033[1mSingle-node baseline\033[0m: node %s  (WSL -> %s, Windows -> %s), DUR=%s, HOP=%s\n' \
  "$NODE" "$ESP" "$DIRECT" "$DUR" "$HOP"
[[ $DUR == *s && $DUR_S =~ ^[0-9]+$ ]] || die "DUR must be in seconds, e.g. 30s"
[[ -x wrk2/wrk ]] || die "wrk2 not built: cd wrk2 && make"
command -v python3 > /dev/null || die "python3 missing"
[[ -x $WINCURL && -x $WINPING ]] || die "Windows curl.exe/ping.exe not found (WSL interop off?)"
[[ $(curl -s -m 3 "http://$ESP/ping") == ok ]] ||
  die "no /ping reply via $ESP. ESP on? Forward added? (esp-forward.ps1 status)"
[[ $("$WINCURL" -s -m 3 "http://$DIRECT/ping") == ok ]] ||
  die "Windows can't reach $DIRECT directly. Hotspot on?"

mkdir -p "$OUT"/{hop,endpoints,sweep}
{
  echo "date: $(date -Is)"
  echo "git: $(git -C .. rev-parse --short HEAD 2>/dev/null || echo unknown)"
  echo "node: $NODE  forward: $ESP  direct: $DIRECT"
  echo "wsl networking: $(wslinfo --networking-mode 2>/dev/null || echo unknown)  kernel: $(uname -r)"
  echo "wrk: ${WRK[*]} -d $DUR   low rate: $LOW_RATE   sweep: $RATES"
  echo "hop: $HOP ($HOP_N keep-alive requests per path, $ICMP_N ICMP pings)"
} > "$OUT/meta.txt"
fetch_stats "$NODE" "$OUT/esp_stats_before.json"
echo "results -> $(realpath "$OUT")"

# ---------------------------------------------------------------- part 1: hops
if [[ $HOP != none ]]; then
  stage "hop A: Windows -> ESP direct ($DIRECT)"
  hop_curl "$WINCURL" NUL "http://$DIRECT/ping" "$OUT/hop/A_win_direct.txt"
  if [[ $HOP == full ]]; then
    stage "hop B: Windows -> port forward ($ESP)"
    hop_curl "$WINCURL" NUL "http://$ESP/ping" "$OUT/hop/B_win_forward.txt"
    stage "hop C: WSL -> port forward ($ESP)"
    hop_curl curl /dev/null "http://$ESP/ping" "$OUT/hop/C_wsl_forward.txt"
  fi
  stage "hop D: ICMP ping from Windows ($ICMP_N x 1 s)"
  "$WINPING" -n "$ICMP_N" "$DIRECT" > "$OUT/hop/D_icmp.txt" &
  wait_bar $! "$ICMP_N" pings "cat '$OUT/hop/D_icmp.txt' 2>/dev/null | grep -c 'time[=<]'"
fi

# ---------------------------------------------------------------- part 2: endpoints
stage "seed 50 restaurants (post-detail)"
seed_details "$ESP" || die "seeding failed"

for ep in "${ENDPOINTS[@]}"; do
  stage "endpoint $ep @ $LOW_RATE req/s"
  case $ep in
    ping)   wrk_run "$OUT/endpoints/$ep" "$LOW_RATE" "http://$ESP/ping" ;;
    static) wrk_run "$OUT/endpoints/$ep" "$LOW_RATE" "http://$ESP/" ;;
    cpu200) wrk_run "$OUT/endpoints/$ep" "$LOW_RATE" "http://$ESP/cpu?iters=200" ;;
    *)      wrk_run "$OUT/endpoints/$ep" "$LOW_RATE" -s "workloads/simple-$ep.lua" "http://$ESP" ;;
  esac
done

# ---------------------------------------------------------------- part 3: sweep
for r in "${RATE_LIST[@]}"; do
  stage "sweep /ping @ $r req/s"
  wrk_run "$OUT/sweep/exp-R$r" "$r" "http://$ESP/ping"
done

# ---------------------------------------------------------------- summary
echo
python3 summarize.py "$OUT" || echo "summarize.py failed; raw results are in $OUT"
