#!/usr/bin/env bash
# Runs several curves one after another, unattended (default: the overnight list in README "Test plan").
#   ./queue.sh                      run inside WSL from load-generation/, leave the terminal open
#
# 0. Preflight: reboots every board the jobs use and checks each answers as itself (X-Node).
# 1. Smoke test: every job once at a low load (1 trial, 5 s), so a broken workload fails in the
#    first few minutes, while you're still there. Any failure stops the queue before the long runs.
#    Smoke results are moved into the queue folder (results/ only gets the real curves).
# 2. The real runs, in order. Before every curve the job's boards are rebooted and the queue waits
#    until all are back at idle memory (same fresh state for every curve; a board that doesn't come
#    back gets "NEEDS ATTENTION ... replug it" and the queue waits for it). A run that fails (curve.sh
#    exits non-zero) is retried after RETRY_WAIT seconds, up to ATTEMPTS tries in all; then skipped.
#    (Before every trial curve.sh also waits for all boards to be back at idle memory: lib.sh
#    wait_recovered.)
#
# Two kinds of job:
#   full curve:  curve.sh settings, e.g. "WORKLOAD=static DUR=30s NODES=1,2 START=100"
#   check:       "CHECK=<X> <settings>": is an earlier max point X still right (ballpark)? Runs 3 trials
#                at X and at 1.25 X (rounded down to a multiple of the board count). MATCH if X is
#                underloaded and 1.25 X overloaded (curve.sh's search rule: median p99 <= SLO_MS and
#                throughput >= 90% of the load); otherwise MISMATCH and the full curve is run right away
#                with the same settings (START etc. apply to it).
#
# Output: ../results/queue-<stamp>/queue.log (one line per event: START / OK / CHECK / ISSUE / FAIL /
#         DONE) and one full log per run (and per board preparation) next to it. Ctrl-C stops the queue.
# Settings (env): RETRY_WAIT (default 60), ATTEMPTS (default 3), SMOKE=0 skips the smoke test.
# Edit JOBS to change the queue (never while a queue is running: bash reads the script as it goes).
set -uo pipefail
cd "$(dirname "$0")"

# One job per line: curve.sh settings separated by spaces. Write lists with commas
# (NODES=1,2,3  RATES=100,180,250); they become curve.sh's space-separated NODES="1 2 3".
# 2026-12-15 evening: F1 (board 1 flashed with F1_MODE as the frontend, boards 2-4 as backends). NODES=1
# because wrk2 only talks to the frontend; boards 2-4 must be on but are not rebooted or checked here.
# IDLE_KB=170: the frontend idles with more free memory (~180-200 KB) than a normal board (~160 KB).
# Never use it for normal boards: they would never count as recovered.
JOBS=(
  "WORKLOAD=cpu:5000 NODES=1 IDLE_KB=170 RATES=16,20,25,30"
  "WORKLOAD=detail NODES=1 IDLE_KB=170 RATES=25,40,50,75"
)
# Earlier lists:
#   S3 + S4 (done 2026-12-13, queue-20261213-020753): "WORKLOAD=static DUR=30s" "WORKLOAD=cpu:200 DUR=30s"
#     "WORKLOAD=cpu:1000 DUR=30s" "WORKLOAD=cpu:5000 DUR=30s" "WORKLOAD=mixed"
#   M1 first try (queue-20261213-141845, stopped at job 4): static / cpu:200 DUR=30s on NODES 1,2,3,4,5 and
#     1,2,3 (START = 50 x boards)
#   2026-12-14 daytime (queue-20261214-131730, stopped in job 13): C1 "WORKLOAD=static DUR=30s TRIALS=3
#     RATES=100,180,250 NODES=1 / 1,2 / 1,2,3,4,5", "WORKLOAD=mixed RATES=450,500 NODES=1", then static and
#     cpu:200 DUR=30s on NODES 1,2,3,4,5 / 1,2,3 / 1,2 / 1,2,3,4 / 1 (START = 50 x boards)
#   2026-12-14/15 night (queue-20261215-004724; jobs 1-8 done, 9-12 not run): static / cpu:200 DUR=30s
#     NODES=1 START=50, CHECK=100 cpu:1000, CHECK=16 cpu:5000, then static / cpu:200 checks on 2 (450, 550),
#     3 (150, 600), 4 (600, 1000) and 5 boards (250, 625)
#   2026-12-15 daytime (queue-20261215-105709, all 7 done): static / cpu:200 DUR=30s NODES=1 RATES=200,300
#     (firmware comparison), static / cpu:200 DUR=30s on NODES 1,2,3,4 (START=200) and 1,2,3,4,5 (START=250),
#     cpu:200 DUR=30s NODES=1,2 START=100
RETRY_WAIT=${RETRY_WAIT:-60}; ATTEMPTS=${ATTEMPTS:-3}; SMOKE=${SMOKE:-1}

QDIR=../results/queue-$(date +%Y%m%d-%H%M%S)
mkdir -p "$QDIR/smoke"
QLOG=$QDIR/queue.log
note() { printf '%s %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "$QLOG"; }
trap 'note "STOPPED (Ctrl-C)"; exit 130' INT TERM

# run_curve <log> <env assignments...>: curve.sh with its output on screen and in <log>; returns its exit code
run_curve() {
  local log=$1; shift
  env "$@" ./curve.sh 2>&1 | tee "$log"
  return "${PIPESTATUS[0]}"
}
folder_of() { grep -o 'results -> .*' "$1" | tail -1 | sed 's/^results -> //'; }  # result folder a log names
label_of() { tr ' =:,' '____' <<< "$1"; }
# job_args <job>: the job's settings as curve.sh env assignments in the array kv (commas -> spaces);
# a CHECK=<X> setting is taken out into CHK (empty for a full-curve job)
job_args() {
  local e; local -a out=()
  read -ra kv <<< "$1"; kv=("${kv[@]//,/ }"); CHK=
  for e in "${kv[@]}"; do if [[ $e == CHECK=* ]]; then CHK=${e#CHECK=}; else out+=("$e"); fi; done
  kv=("${out[@]}")
}
nodes_of() { local e; for e in "${kv[@]}"; do [[ $e == NODES=* ]] && { echo "${e#NODES=}"; return; }; done; echo 1; }
# smoke_rate: 10 req/s per board (curve.sh needs a multiple of the board count)
smoke_rate() { local -a a; read -ra a <<< "$(nodes_of)"; echo $((10 * ${#a[@]})); }

# prep_boards <log>: reboot the job's boards, then wait until every one is back at idle memory
# (wait_recovered never gives up: a board that doesn't come back gets NEEDS ATTENTION, repeated).
prep_boards() {
  local log=$1 n r; local -a ns; read -ra ns <<< "$(nodes_of)"
  {
    echo "PREP: rebooting boards ${ns[*]}"
    for n in "${ns[@]}"; do
      r=$(curl -s -m 3 "http://$(fwd "$n")/reboot")
      [[ $r == rebooting ]] || echo "  node $n did not accept /reboot (got '${r:0:40}'); waiting for it"
    done
    sleep 15
    AUTO_REBOOT=1 wait_recovered "${ns[@]}"
    echo "PREP: boards ${ns[*]} ready"
  } 2>&1 | tee "$log"
}

# verdict <dir> <rate>: under / over / none, by curve.sh's search rule (median p99 <= SLO_MS and
# throughput >= THR_MIN_PCT % of the load; stall trials already replaced by curve.sh)
verdict() {
  local med n thr
  read -r med n thr _ < <(python3 curve_summary.py --decide "$1" "$2" 2>/dev/null)
  [[ ${n:-0} =~ ^[1-9][0-9]*$ ]] || { echo none; return; }
  if awk -v m="$med" -v t="$thr" -v r="$2" -v s="${SLO_MS:-500}" -v f="${THR_MIN_PCT:-90}" \
       'BEGIN {exit !(m <= s && t >= r * f / 100)}'; then echo under; else echo over; fi
}
# point_str <dir> <rate>: "median p99 X ms, throughput Y" for the log
point_str() {
  local med n thr
  read -r med n thr _ < <(python3 curve_summary.py --decide "$1" "$2" 2>/dev/null)
  printf 'median p99 %s ms, throughput %s (%s trials)' "${med:-nan}" "${thr:-nan}" "${n:-0}"
}

# run_job <num> <kind> <env assignments...>: one curve.sh run with board preparation and retries.
# Sets RUN_DIR to the result folder; returns 0 if a run finished.
run_job() {
  local num=$1 kind=$2; shift 2
  local attempt log rc reason
  RUN_DIR=
  for ((attempt = 1; attempt <= ATTEMPTS; attempt++)); do
    log=$QDIR/$num-$(label_of "$job")-$kind-try$attempt.log
    note "START $num/${#JOBS[@]} ($kind): $job (attempt $attempt)"
    prep_boards "${log%.log}-prep.log"
    run_curve "$log" "$@"; rc=$?
    RUN_DIR=$(folder_of "$log")
    (( rc == 130 )) && { note "STOPPED"; exit 130; }
    (( rc == 0 )) && return 0
    reason=$(grep -o 'ERROR:.*' "$log" | tail -1 | sed 's/\x1b\[[0-9;]*m//g')
    note "ISSUE $num: curve.sh exited $rc: ${reason:-see $log}${RUN_DIR:+ (partial results: ${RUN_DIR##*/})}"
    if (( attempt < ATTEMPTS )); then
      note "  retrying in $RETRY_WAIT s"; sleep "$RETRY_WAIT"
    fi
  done
  note "FAIL $num: $job ($kind) failed $ATTEMPTS times; skipped"
  return 1
}

# report_curve <num> <dir>: the OK line of a full curve
report_curve() {
  local num=$1 dir=$2 maxp nd ns nr
  maxp=$(grep -o 'MAX POINT.*' "$dir/curve.txt" 2>/dev/null | sed 's/^MAX POINT ([^)]*): //')
  nd=$(sed -n '/^DROPPED/,/^[^ ]/p' "$dir/curve.txt" 2>/dev/null | grep -c '^  ')
  ns=$(sed -n '/^STALL/,/^[^ ]/p' "$dir/curve.txt" 2>/dev/null | grep -c '^  ')
  nr=$(grep -c . "$dir/reboots.txt" 2>/dev/null); nr=${nr:-0}
  note "OK $num/${#JOBS[@]}: $job -> ${dir##*/}: ${maxp:-no max point}; dropped $nd, stalls $ns, reboots $nr"
  (( nd > 0 )) && note "ISSUE $num: $nd dropped trial(s) (board rebooted or lost Wi-Fi); see $dir/curve.txt"
  return 0
}

note "queue: ${#JOBS[@]} jobs -> $QDIR"
for j in "${!JOBS[@]}"; do note "  $((j + 1)). ${JOBS[j]}"; done

# ---------------------------------------------------------------- 0. preflight
# Every board the jobs use: reboot it (clean memory for the first run, and proves the firmware has
# /reboot, which curve.sh needs to fix a stuck board unattended), then check it answers as itself.
. ./lib.sh
ALL_NODES=$(for job in "${JOBS[@]}"; do job_args "$job"; nodes_of; done | tr ' ' '\n' | sort -nu | tr '\n' ' ')
note "PREFLIGHT: rebooting boards $ALL_NODES"
for n in $ALL_NODES; do
  r=$(curl -s -m 3 "http://$(fwd "$n")/reboot")
  [[ $r == rebooting ]] || { note "FAIL preflight: node $n did not accept /reboot (got '${r:0:40}'): flash the current firmware, check it's on"; exit 1; }
done
sleep 15
for n in $ALL_NODES; do
  for try in 1 2 3 4 5 6; do
    xn=$(curl -s -m 3 -D - -o /dev/null "http://$(fwd "$n")/ping" | tr -d '\r' | awk -F': ' 'tolower($1) == "x-node" {print $2}')
    [[ -n $xn ]] && break; sleep 5
  done
  [[ $xn == "$n" ]] || { note "FAIL preflight: port 1800$n answered as node '${xn:-none}' (want $n): wrong NODE_NUM flashed, or board off"; exit 1; }
  free=$(curl -s -m 3 "http://$(fwd "$n")/stats" | grep -o '"heap_free":[0-9]*' | cut -d: -f2)
  note "  node $n ok (X-Node $xn, free memory $(( ${free:-0} / 1024 )) KB)"
done

# ---------------------------------------------------------------- 1. smoke test
if [[ $SMOKE != 0 ]]; then
  note "SMOKE TEST: each job once at 10 req/s per board, 1 trial x 5 s"
  for job in "${JOBS[@]}"; do
    log=$QDIR/smoke/$(label_of "$job").log
    job_args "$job"; SMOKE_RATE=$(smoke_rate)
    run_curve "$log" "${kv[@]}" RATES=$SMOKE_RATE TRIALS=1 DUR=5s; rc=$?
    dir=$(folder_of "$log")
    (( rc == 130 )) && { note "STOPPED"; exit 130; }
    res=$([[ -n $dir && -d $dir ]] && python3 curve_summary.py --decide "$dir" "$SMOKE_RATE")
    read -r _ n thr _ <<< "${res:-nan 0 nan 0}"
    [[ -n $dir && -d $dir ]] && mv "$dir" "$QDIR/smoke/"
    if (( rc != 0 )) || ! [[ $n =~ ^[1-9] ]] || ! awk -v t="$thr" -v r="$SMOKE_RATE" 'BEGIN {exit !(t >= r / 2)}'; then
      note "FAIL smoke: $job (exit $rc, valid trials ${n:-0}, throughput ${thr:-nan}); see $log"
      note "queue stopped before the long runs: fix this and start again"
      exit 1
    fi
    nx=$(grep -o 'Non-2xx or 3xx responses: [0-9]*' "$QDIR/smoke/${dir##*/}/R$SMOKE_RATE/t1.txt" 2>/dev/null | grep -o '[0-9]*$')
    note "OK smoke: $job (throughput $thr req/s${nx:+, non-2xx $nx})"
  done
fi

# ---------------------------------------------------------------- 2. real runs
ok=0; failed=(); matched=(); rerun=()
for j in "${!JOBS[@]}"; do
  job=${JOBS[j]}; job_args "$job"; num=$((j + 1))
  if [[ -n $CHK ]]; then
    read -ra NS <<< "$(nodes_of)"; nb=${#NS[@]}
    up=$(( CHK * 5 / 4 / nb * nb ))
    (( up > CHK )) || up=$(( CHK + nb ))
    if run_job "$num" check "${kv[@]}" RATES="$CHK $up" TRIALS=3; then
      v1=$(verdict "$RUN_DIR" "$CHK"); v2=$(verdict "$RUN_DIR" "$up")
      detail="$CHK req/s: $v1 ($(point_str "$RUN_DIR" "$CHK")); $up req/s: $v2 ($(point_str "$RUN_DIR" "$up"))"
      if [[ $v1 == under && $v2 == over ]]; then
        note "OK $num/${#JOBS[@]}: CHECK MATCH: max point $CHK holds -> ${RUN_DIR##*/}: $detail"
        matched+=("$num"); ok=$((ok + 1)); continue
      fi
      note "CHECK $num MISMATCH: $detail -> running the full curve"
    else
      note "CHECK $num could not run -> running the full curve"
    fi
    rerun+=("$num")
  fi
  if run_job "$num" curve "${kv[@]}"; then
    report_curve "$num" "$RUN_DIR"; ok=$((ok + 1))
  else
    failed+=("$num")
  fi
done
note "DONE: $ok of ${#JOBS[@]} jobs finished; checks matched: ${matched[*]:-none}; re-run as full curves: ${rerun[*]:-none}${failed:+; failed: ${failed[*]}}"
