#!/usr/bin/env bash
# One load-latency curve, Lab 2 method (cse453-au25/docs/lab2.md): every load point is run TRIALS
# times (reset /stats -> wrk2 -> save /stats from every board), then curve_summary.py plots load vs
# mean p99 with std-dev error bars and reports the max point (highest throughput with p99 <= 500 ms).
#
# Two ways to pick the loads:
#   search (default): Lab 2's procedure, automated. Start at START req/s and double until the load is
#                     overloaded (Lab 2: "a sharp rise in latency or a decrease in throughput": median
#                     p99 of its trials > SLO_MS, or median throughput < THR_MIN_PCT % of the offered
#                     load), then bisect between the last
#                     underloaded and the first overloaded load BISECT times (or until they are within
#                     GAP %). If START is already overloaded it halves instead.
#   fixed:            set RATES="100 200 300" to run exactly those loads.
#
# Run inside WSL. Examples:
#   WORKLOAD=detail DIST=const ./curve.sh                                 # Lab 2 assignment 1, 1 board
#   WORKLOAD=static START=50 DUR=30s ./curve.sh
#   WORKLOAD=static NODES="1 2 3" START=150 ./curve.sh                    # setup A, 3 boards
#   WORKLOAD=detail NODES="1 2 3" TARGET=lb START=150 ./curve.sh          # setup B (lb\lb.ps1 start first)
#   WORKLOAD=static RATES="100 200 300" TRIALS=5 ./curve.sh               # fixed loads
#
# Settings (env vars):
#   WORKLOAD  ping | static | cpu:N | detail | review | reservation | mixed         (default static)
#   NODES     boards, e.g. "1" or "1 2 3"                                           (default 1)
#   TARGET    direct = port forwards, one wrk2 thread per board (workloads/multi.lua)
#             lb     = nginx on 127.0.0.1:18080 (lb\lb.ps1), which shards by restaurant_name
#   DIST      exp | const                                                          (default exp)
#   START     first load of the search, req/s                                      (default 25)
#   MAX_RATE  stop doubling above this                                              (default 3200)
#   BISECT    bisection steps after doubling                                        (default 3)
#   GAP       stop bisecting when the bracket is within GAP % of the overloaded load (default 10)
#   RATES     fixed loads instead of the search, space separated
#   TRIALS    runs per load (Lab 2: at least 5)                                     (default 5)
#   CONNS     connections per board, 1..10 (ESP slots); 4 measured clean, see conns_check.sh (default 4)
#   DUR       seconds per run (Lab 2 recommends 1 minute)                          (default 60s)
#   SLO_MS    tail-latency threshold for the max point and the search               (default 500)
#   THR_MIN_PCT  the search also calls a load overloaded when throughput < this % of it (default 90)
#   LINK_CHECK=0 skips the start-up link check; LINK_P90_MS = its p90 limit        (default 100)
# With TARGET=direct and N boards, every load must be a multiple of N (wrk2 splits it across
# threads); the search rounds its loads down to a multiple of N.
set -uo pipefail
cd "$(dirname "$0")"
. ./lib.sh

WORKLOAD=${WORKLOAD:-static}; NODES=${NODES:-1}; TARGET=${TARGET:-direct}; DIST=${DIST:-exp}
START=${START:-25}; MAX_RATE=${MAX_RATE:-3200}; BISECT=${BISECT:-3}; GAP=${GAP:-10}; RATES=${RATES:-}
AUTO_REBOOT=${AUTO_REBOOT:-1}  # reboot a board whose memory stays stuck (lib.sh wait_recovered)
TRIALS=${TRIALS:-5}; CONNS=${CONNS:-4}; DUR=${DUR:-60s}; DUR_S=${DUR%s}; SLO_MS=${SLO_MS:-500}; THR_MIN_PCT=${THR_MIN_PCT:-90}
export SLO_MS
LB=127.0.0.1:18080
read -ra NODE_LIST <<< "$NODES"; read -ra RATE_LIST <<< "$RATES"
N=${#NODE_LIST[@]}
isint() { [[ $1 =~ ^[1-9][0-9]*$ ]]; }

# ---------------------------------------------------------------- validate settings
[[ $DUR == *s ]] && isint "$DUR_S" || die "DUR must be in seconds, e.g. 60s"
isint "$TRIALS" || die "TRIALS must be a positive integer"
isint "$CONNS" && (( CONNS <= 10 )) || die "CONNS must be 1..10 (the ESP keeps at most 10 connections)"
(( CONNS > 4 )) && echo "note: CONNS=$CONNS leaves little room in the ESP's 10 slots; watch for socket errors (see conns_check.sh)"
[[ $DIST == exp || $DIST == const ]] || die "DIST must be exp or const"
[[ $TARGET == direct || $TARGET == lb ]] || die "TARGET must be direct or lb"
isint "$START" && isint "$MAX_RATE" || die "START and MAX_RATE must be positive integers"
[[ $BISECT =~ ^[0-9]+$ ]] && isint "$GAP" || die "BISECT must be >= 0 and GAP a positive integer"
[[ $SLO_MS =~ ^[0-9]+(\.[0-9]+)?$ ]] || die "SLO_MS must be a number"
isint "$THR_MIN_PCT" && (( THR_MIN_PCT <= 100 )) || die "THR_MIN_PCT must be 1..100"
(( N > 0 )) || die "NODES is empty"
for n in "${NODE_LIST[@]}"; do [[ $n =~ ^[1-9][0-9]?$ ]] || die "bad node '$n' in NODES"; done
[[ $(printf '%s\n' "${NODE_LIST[@]}" | sort -u | wc -l) -eq $N ]] || die "NODES has duplicates"

WPATH=; SCRIPT=
case $WORKLOAD in
  ping)   WPATH=/ping ;;
  static) WPATH=/ ;;
  cpu:*)  [[ ${WORKLOAD#cpu:} =~ ^[0-9]+$ ]] || die "use WORKLOAD=cpu:<iters>, e.g. cpu:200"
          WPATH="/cpu?iters=${WORKLOAD#cpu:}" ;;
  detail|review|reservation|mixed) SCRIPT=workloads/simple-$WORKLOAD.lua ;;
  *) die "unknown WORKLOAD '$WORKLOAD'" ;;
esac
[[ -n $SCRIPT && $TARGET == direct && $N -gt 1 ]] &&
  die "$WORKLOAD on several boards needs the load balancer (TARGET=lb) to shard by restaurant"

# wrk2 splits -R and -c across threads with integer division: keep them exact.
if [[ $TARGET == direct && -z $SCRIPT ]]; then
  THREADS=$N   # one wrk2 thread pinned to each board
  TARGET_ARGS=(-s workloads/multi.lua "http://$(fwd "${NODE_LIST[0]}")")
  export WRK_NODES="$NODES" WRK_PATH="$WPATH"
elif [[ $TARGET == direct ]]; then
  THREADS=1; TARGET_ARGS=(-s "$SCRIPT" "http://$(fwd "${NODE_LIST[0]}")")
elif [[ -n $SCRIPT ]]; then
  THREADS=1; TARGET_ARGS=(-s "$SCRIPT" "http://$LB")
else
  THREADS=1; TARGET_ARGS=("http://$LB$WPATH")
fi
TOTAL_CONNS=$((CONNS * N))
(( TOTAL_CONNS % THREADS == 0 )) || die "CONNS x boards ($TOTAL_CONNS) must be divisible by $THREADS threads"
for r in "${RATE_LIST[@]}"; do
  isint "$r" || die "bad rate '$r' (whole req/s only)"
  (( r % THREADS == 0 )) || die "rate $r must be a multiple of $THREADS (wrk2 splits it across threads)"
done
WRK=(./wrk2/wrk -D "$DIST" -t "$THREADS" -c "$TOTAL_CONNS" -L)
fit() { local r=$(( $1 / THREADS * THREADS )); echo $(( r < THREADS ? THREADS : r )); }  # round to a multiple

# ---------------------------------------------------------------- preflight
if (( ${#RATE_LIST[@]} > 0 )); then
  MODE=fixed; TOTAL=$(( ${#RATE_LIST[@]} * TRIALS ))
  PLAN="loads [$RATES] x $TRIALS trials x $DUR (~$(( (TOTAL * (DUR_S + 5) + 59) / 60 )) min)"
else
  MODE=search; TOTAL="?"
  PLAN="search from $(fit "$START") req/s (double, then $BISECT bisections), $TRIALS trials x $DUR per load (~$(( (8 * TRIALS * (DUR_S + 5) + 59) / 60 )) min for 8 loads)"
fi
STAGE=0
NAME=$(printf 'curve-%s-n%s-%s-%s' "${WORKLOAD/:/}" "$N" "$TARGET" "$DIST")
OUT=../results/$NAME-$(date +%Y%m%d-%H%M%S)
printf '\033[1m%s\033[0m: boards [%s], %s, SLO %s ms\n' "$NAME" "$NODES" "$PLAN" "$SLO_MS"
[[ -x wrk2/wrk ]] || die "wrk2 not built: cd wrk2 && make"
command -v python3 > /dev/null || die "python3 missing"
[[ -x $WINCURL && -x $WINPING ]] || die "Windows curl.exe/ping.exe not found (WSL interop off?)"
for n in "${NODE_LIST[@]}"; do
  [[ $(curl -s -m 3 "http://$(fwd "$n")/ping") == ok ]] ||
    die "node $n: no /ping via $(fwd "$n"). Board on? Forward added? (esp-forward.ps1 status)"
done
[[ $TARGET == lb && $(curl -s -m 3 "http://$LB/ping") != ok ]] &&
  die "no /ping via the load balancer $LB. Started it? (lb\\lb.ps1 start -Nodes ${NODES// /,})"

echo "link check (Windows -> each board):"
for n in "${NODE_LIST[@]}"; do
  link_check "$n" || die "node $n link is not clean (want /ping p90 <= ${LINK_P90_MS:-100} ms, <= ${LINK_MAX_LOST:-3} of 10 pings lost). Retry, or LINK_CHECK=0"
done

mkdir -p "$OUT"
{
  echo "date: $(date -Is)"
  echo "git: $(git -C .. rev-parse --short HEAD 2>/dev/null || echo unknown)"
  echo "workload: $WORKLOAD  boards: $NODES  target: $TARGET  dist: $DIST  slo_ms: $SLO_MS"
  echo "mode: $MODE  $PLAN"
  echo "wrk: ${WRK[*]} -d $DUR -R <rate> ${TARGET_ARGS[*]}   conns/board: $CONNS"
  [[ -z $SCRIPT && $TARGET == direct ]] && echo "multi.lua: WRK_NODES='$WRK_NODES' WRK_PATH='$WRK_PATH'"
  echo "wsl networking: $(wslinfo --networking-mode 2>/dev/null || echo unknown)"
} > "$OUT/meta.txt"
save_stats "$OUT/start" "${NODE_LIST[@]}"
echo "results -> $(realpath "$OUT")"

if [[ $WORKLOAD == detail || $WORKLOAD == mixed ]]; then
  echo "seeding restaurants:"
  seed_details "$([[ $TARGET == lb ]] && echo "$LB" || fwd "${NODE_LIST[0]}")" || die "seeding failed"
fi

# ---------------------------------------------------------------- runs
run_point() {  # run_point <rate> [count]: count (default TRIALS) runs at one load, numbered after earlier ones
  local r=$1 count=${2:-$TRIALS} t k left n
  mkdir -p "$OUT/R$r"
  local k0; k0=$(ls "$OUT/R$r"/t*.txt 2>/dev/null | wc -l)
  for ((t = 1; t <= count; t++)); do
    k=$((k0 + t))
    left=$([[ $MODE == fixed ]] && echo "   (~$(( ((TOTAL - STAGE) * (DUR_S + 5) + 59) / 60 )) min left)")
    stage "load $r req/s  trial $t/$count$([[ -n ${2:-} ]] && echo " (re-run)")$left"
    wait_recovered "${NODE_LIST[@]}"
    if (( ${#REBOOTED_NODES[@]} )); then
      # A deliberate reboot (stuck memory): save the board's fresh /stats as this run's baseline, so
      # curve_summary.py doesn't take the new boot_count for a crash; refill the emptied tables.
      echo "R$r/t$k: rebooted node(s) ${REBOOTED_NODES[*]} before this run (memory stuck)" >> "$OUT/reboots.txt"
      for n in "${REBOOTED_NODES[@]}"; do fetch_stats "$n" "$OUT/R$r/t$k.pre.node$n.stats.json"; done
      if [[ $WORKLOAD == detail || $WORKLOAD == mixed ]]; then
        seed_details "$([[ $TARGET == lb ]] && echo "$LB" || fwd "${NODE_LIST[0]}")" || die "re-seeding after a reboot failed"
      fi
    fi
    reset_stats "${NODE_LIST[@]}"
    run_wrk "$OUT/R$r/t$k.txt" "${WRK[@]}" -d "$DUR" -R "$r" "${TARGET_ARGS[@]}"
    save_stats "$OUT/R$r/t$k" "${NODE_LIST[@]}"
    echo "R$r/t$k" >> "$OUT/order.txt"   # run order, for the health check
    sleep 2  # let queues drain before the next run
  done
}

# judge <rate>: runs the point, then sets VERDICT to "under" or "over" (median p99 of its valid
# trials vs SLO; the median, so one Wi-Fi outage can't flip the decision). If no trial was valid
# (e.g. the board never answered), it waits for recovery and runs the point once more, then dies.
# (Sets a variable instead of printing, so it runs in this shell and die/STAGE work.)
# replace_stalls <rate>: re-runs that load's STALL trials once (see curve_summary.py: p99 > SLO at
# full throughput while the load's median is under it, i.e. the hotspot stalled), so the load keeps
# TRIALS trials in its means.
replace_stalls() {
  local st; st=$(python3 curve_summary.py --decide "$OUT" "$1" | awk '{print $4}')
  [[ $st =~ ^[1-9][0-9]*$ ]] || return 0
  printf '\033[33m  => %s stall trial(s) at %s req/s (link stall, not load): re-running %s\033[0m\n' "$st" "$1" "$st"
  run_point "$1" "$st"
}

judge() {
  local r=$1 med=nan n=0 thr=nan
  run_point "$r"
  replace_stalls "$r"
  read -r med n thr _ < <(python3 curve_summary.py --decide "$OUT" "$r")
  if ! { [[ ${n:-0} =~ ^[0-9]+$ ]] && (( n > 0 )); }; then
    printf '\033[33m  => no valid trial at %s req/s; running it once more\033[0m\n' "$r"
    run_point "$r"
    read -r med n thr _ < <(python3 curve_summary.py --decide "$OUT" "$r")
  fi
  [[ ${n:-0} =~ ^[0-9]+$ ]] && (( n > 0 )) || die "no valid trial at $r req/s, twice (board unresponsive, reboot or link outage); see $OUT"
  # Lab 2: overload = "a sharp rise in latency or a decrease in throughput"
  local why=
  awk -v m="$med" -v s="$SLO_MS" 'BEGIN {exit !(m > s)}' && why="median p99 $(printf '%.1f' "$med") ms > $SLO_MS ms"
  awk -v t="$thr" -v r="$r" -v f="$THR_MIN_PCT" 'BEGIN {exit !(t < r * f / 100)}' &&
    why="${why:+$why; }throughput $(printf '%.1f' "$thr") < ${THR_MIN_PCT}% of $r req/s"
  if [[ -z $why ]]; then
    printf '\033[32m  => %s req/s: median p99 %.1f ms, throughput %.1f: underloaded\033[0m\n' "$r" "$med" "$thr"
    VERDICT=under
  else
    printf '\033[33m  => %s req/s: %s: overloaded\033[0m\n' "$r" "$why"
    VERDICT=over
  fi
}

if [[ $MODE == fixed ]]; then
  for r in "${RATE_LIST[@]}"; do run_point "$r"; replace_stalls "$r"; done
else
  under=0; over=0; r=$(fit "$START")
  # 1. bracket the max point: double while underloaded (halve if START is already overloaded)
  while :; do
    judge "$r"
    if [[ $VERDICT == under ]]; then
      under=$r; (( over > 0 )) && break
      (( r * 2 > MAX_RATE )) && { echo "  reached MAX_RATE ($MAX_RATE) without overload; stopping"; break; }
      r=$(fit $(( r * 2 )))
    else
      over=$r; (( under > 0 )) && break
      (( r / 2 < THREADS )) && { echo "  overloaded even at $r req/s; stopping"; break; }
      r=$(fit $(( r / 2 )))
    fi
  done
  # 2. bisect between the last underloaded and the first overloaded load
  if (( under > 0 && over > 0 )); then
    for ((k = 0; k < BISECT; k++)); do
      (( (over - under) * 100 <= GAP * over )) && break
      r=$(fit $(( (under + over) / 2 )))
      (( r <= under || r >= over )) && break
      judge "$r"
      if [[ $VERDICT == under ]]; then under=$r; else over=$r; fi
    done
    echo "  bracket: underloaded at $under req/s, overloaded at $over req/s"
  fi
fi

echo
python3 curve_summary.py "$OUT" || echo "curve_summary.py failed; raw results are in $OUT"
