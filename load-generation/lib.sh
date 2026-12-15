# Shared helpers for baseline.sh and curve.sh. Source it (". ./lib.sh"); don't run it.
# stage() uses STAGE/TOTAL; run_wrk() uses DUR_S. All latencies come from inside the
# measuring tools, so WSL/Windows process start-up never enters the numbers.

WINCURL=/mnt/c/Windows/System32/curl.exe
WINPING=/mnt/c/Windows/System32/PING.EXE

die() { printf '\n\033[31mERROR:\033[0m %s\n' "$*"; exit 1; }
stage() { STAGE=$((STAGE + 1)); printf '\n\033[1m[%s/%s] %s\033[0m\n' "$STAGE" "$TOTAL" "$*"; }

fwd() { echo "127.0.0.1:$((18000 + $1))"; }        # node -> its port forward (reachable from WSL)
direct_ip() { echo "192.168.137.$((100 + $1))"; }  # node -> its static IP (reachable from Windows)

bar() {  # bar <done> <total> <unit>
  local w=30 d=${1//[^0-9]/} t=$2
  d=$((10#${d:-0})); (( d > t )) && d=$t  # tolerate odd progress output
  local f=$(( t > 0 ? d * w / t : w ))
  printf '\r  [%s%s] %s/%s %s ' "$(printf '%*s' "$f" '' | tr ' ' '#')" \
    "$(printf '%*s' $((w - f)) '' | tr ' ' '-')" "$d" "$t" "$3"
}

wait_bar() {  # wait_bar <pid> <total> <unit> <command printing progress so far>
  local pid=$1
  while kill -0 "$pid" 2>/dev/null; do bar "$(eval "$4")" "$2" "$3"; sleep 0.5; done
  wait "$pid"; local rc=$?
  bar "$2" "$2" "$3"; echo
  return $rc
}

# run_wrk <outfile> <wrk2 command...>: runs wrk2 (DUR_S seconds) with a progress bar,
# then prints its key lines.
run_wrk() {
  local out=$1; shift
  local t0=$SECONDS
  timeout $((DUR_S + 30)) "$@" > "$out" 2>&1 &
  wait_bar $! "$DUR_S" s "echo \$((SECONDS - $t0))" || echo "  wrk2 exited non-zero (see $out)"
  grep -E '^ *(50|99)\.000%|Requests/sec \(Thr|Non-2xx|Socket errors' "$out" | sed 's/^/    /'
}

# wait_recovered <node...>: before a run, wait until every board answers /stats with its free memory
# back at idle level (>= IDLE_KB, default 140 KB; ~160 KB when idle). After an overload a board can
# stay unresponsive for a while; a run started then would measure the recovery, not its load.
# Never gives up: a run on a board that hasn't recovered measures the damage, not the load.
# A board that answers but stays below idle memory for RECOVER_S (default 120) s is rebooted with
# GET /reboot if AUTO_REBOOT=1 (curve.sh sets it; needs the firmware's /reboot endpoint), at most
# MAX_REBOOTS (default 2) times per wait; the nodes rebooted are left in REBOOTED_NODES for the
# caller. If that's not possible (no answer, old firmware, reboots used up) it prints a
# "NEEDS ATTENTION" line (repeated every ALERT_EVERY_S, default 300) asking for the board to be
# replugged, and keeps waiting; a replugged board boots with idle memory, so the run then continues.
declare -A LAST_STATS  # node -> file holding its latest /stats (set by fetch_stats)
declare -A NO_REBOOT   # node -> 1 once its firmware turned out to have no /reboot
REBOOTED_NODES=()

# reboot_board <node>: GET /reboot (no waiting; the caller gives the board REBOOT_SETTLE_S to boot,
# join Wi-Fi and settle, since CPU-util calibration wants ~5 s idle). Returns 1 if the board
# didn't accept.
reboot_board() {
  local r; r=$(curl -s -m 3 "http://$(fwd "$1")/reboot")
  if [[ $r != rebooting ]]; then
    [[ -n $r ]] && { NO_REBOOT[$1]=1; printf '\n  (node %s has no /reboot: flash the current firmware)\n' "$1"; }
    return 1
  fi
  printf '\n  REBOOTED node %s (free memory stuck below %s KB); waiting for it to come back' "$1" "${IDLE_KB:-140}"
  REBOOTED_NODES+=("$1")
}

# All boards are checked on every pass (every 2 s), each with its own RECOVER_S timer that starts
# when the wait starts, so several stuck boards are rebooted together, not one after another.
wait_recovered() {
  local n free lab t0=$SECONDS waited=0 alerted=0 last_alert=0 alert_now
  local -a pending=() still=() rebooting=() attention=()
  local -A since=() reboots=() labs=()
  REBOOTED_NODES=()
  for n in "$@"; do
    # The /stats saved after the previous run normally already shows the board recovered: then
    # send nothing, because an extra request here would take one of the ESP's 10 connection slots.
    free=$(grep -o '"heap_free":[0-9]*' "${LAST_STATS[$n]:-/dev/null}" 2>/dev/null | cut -d: -f2)
    [[ $free =~ ^[0-9]+$ ]] && (( free >= ${IDLE_KB:-140} * 1024 )) && continue
    pending+=("$n"); since[$n]=$SECONDS; reboots[$n]=0
  done
  (( ${#pending[@]} )) || return 0
  while :; do
    still=(); rebooting=(); attention=()
    for n in "${pending[@]}"; do
      free=$(curl -s -m 3 "http://$(fwd "$n")/stats" | grep -o '"heap_free":[0-9]*' | cut -d: -f2)
      [[ $free =~ ^[0-9]+$ ]] && (( free >= ${IDLE_KB:-140} * 1024 )) && continue  # recovered
      still+=("$n")
      lab="no answer"; [[ $free =~ ^[0-9]+$ ]] && lab="$((free / 1024)) KB"; labs[$n]=$lab
      (( SECONDS - since[$n] >= ${RECOVER_S:-120} )) || continue
      # answering but stuck: reboot it (its timer restarts, so a reboot gets RECOVER_S to come back)
      if (( ${AUTO_REBOOT:-0} && reboots[$n] < ${MAX_REBOOTS:-2} )) && [[ $free =~ ^[0-9]+$ && -z ${NO_REBOOT[$n]:-} ]] &&
         reboot_board "$n"; then
        rebooting+=("$n"); reboots[$n]=$((reboots[$n] + 1))
      else
        attention+=("$n")
      fi
    done
    pending=("${still[@]}")
    (( ${#pending[@]} )) || break
    if (( !waited )); then
      printf '  waiting for node %s to recover (free memory: %s)' "${pending[0]}" "${labs[${pending[0]}]}"
      for n in "${pending[@]:1}"; do printf ', node %s (%s)' "$n" "${labs[$n]}"; done
    fi
    waited=1
    if (( ${#attention[@]} )); then
      alert_now=$(( !alerted || SECONDS - last_alert >= ${ALERT_EVERY_S:-300} ))
      if (( alert_now )); then
        for n in "${attention[@]}"; do
          printf '\n  NEEDS ATTENTION: node %s not recovered after %s s (free memory: %s%s). Still waiting: replug it\n' \
            "$n" $((SECONDS - t0)) "${labs[$n]}" "$( (( reboots[$n] )) && echo ", rebooted ${reboots[$n]} time(s)")"
        done
        alerted=1; last_alert=$SECONDS
      fi
    fi
    if (( ${#rebooting[@]} )); then
      sleep "${REBOOT_SETTLE_S:-12}"  # one wait for all the boards rebooted in this pass
      for n in "${rebooting[@]}"; do since[$n]=$SECONDS; done
    fi
    printf '.'; sleep 2
  done
  (( waited )) && printf ' recovered after %s s\n' $((SECONDS - t0))
  (( alerted )) && printf '  RECOVERED: all boards back at idle memory after %s s\n' $((SECONDS - t0))
  sleep "${SETTLE_S:-1}"  # let the polling connection free its slot
  return 0
}

# reset_stats <node...>, then wait SETTLE_S (default 1) seconds: a closed connection keeps one of
# the ESP's 10 slots until the board (and the port forward) finish closing it, so this lets the
# /reset-stats connection go away before wrk2 opens its connections.
reset_stats() {
  local n
  for n in "$@"; do
    curl -s -m 3 "http://$(fwd "$n")/reset-stats" > /dev/null || echo "  (reset-stats failed on node $n)"
  done
  sleep "${SETTLE_S:-1}"
}

# fetch_stats <node> <file>: GET /stats, up to 3 tries 2 s apart. Right after an overload the board
# can be too busy (or short of memory) to answer at once; the run's results stay valid either way.
fetch_stats() {
  local try
  LAST_STATS[$1]=$2
  for try in 1 2 3; do
    curl -s -m 3 "http://$(fwd "$1")/stats" > "$2" && [[ -s $2 ]] && return 0
    sleep 2
  done
  : > "$2"
  echo "  (node $1 did not answer /stats after 3 tries; wrk2 results kept, board-side numbers missing)"
  return 1
}

save_stats() {  # save_stats <file prefix> <node...>  -> <prefix>.node<N>.stats.json
  local p=$1 n; shift
  for n in "$@"; do fetch_stats "$n" "$p.node$n.stats.json"; done
}

seed_details() {  # seed_details <host:port>: posts all 50 sample restaurants
  ESP=$1 python3 - <<'EOF'
import csv, os, urllib.parse, urllib.request
rows = list(csv.DictReader(open('samples/detail_samples.csv')))
for r in rows:
    q = urllib.parse.urlencode({'restaurant_name': r['RestaurantName'], 'location': r['Location'],
                                'style': r['Style'], 'capacity': r['Capacity']})
    urllib.request.urlopen(f"http://{os.environ['ESP']}/post-detail?{q}", timeout=3).read()
print(f"  seeded {len(rows)} restaurants via {os.environ['ESP']}")
EOF
  local rc=$?
  sleep 2  # let the 50 seeding connections free their slots before the first run
  return $rc
}

# link_check <node>: Windows -> ESP, 20 keep-alive /ping requests + 10 ICMP pings.
# Fails if the /ping requests don't all answer, p90 > LINK_P90_MS (default 100: tolerates the ~50 ms
# spikes of the laptop's shared 5 GHz / 2.4 GHz radio) or more than LINK_MAX_LOST of the 10 pings are
# lost (default 3: ICMP is dropped now and then on the shared radio; more means an outage).
# LINK_CHECK=0 skips it.
link_check() {
  [[ ${LINK_CHECK:-1} == 0 ]] && { echo "  node $1: link check skipped (LINK_CHECK=0)"; return 0; }
  local ip args=() i p90 lost
  ip=$(direct_ip "$1")
  for ((i = 0; i < 21; i++)); do args+=(-o NUL "http://$ip/ping"); done
  p90=$("$WINCURL" -s --connect-timeout 3 --max-time 5 -w '%{time_total}\n' "${args[@]}" 2>/dev/null |
    tail -n +2 | awk 'NF {print $1 * 1000}' | sort -n |
    awk '{a[NR] = $1} END {if (NR < 20) print "fail"; else printf "%.1f", a[int(NR * 0.9 + 0.5)]}')
  lost=$("$WINPING" -n 10 "$ip" | tr -d '\r' | sed -n 's/.*Lost = \([0-9]*\).*/\1/p')
  printf '  node %s (%s): /ping p90 %s ms, ICMP lost %s/10\n' "$1" "$ip" "$p90" "${lost:-?}"
  [[ $p90 != fail && $lost =~ ^[0-9]+$ ]] && (( lost <= ${LINK_MAX_LOST:-3} )) &&
    awk -v p="$p90" -v m="${LINK_P90_MS:-100}" 'BEGIN {exit !(p <= m)}'
}
