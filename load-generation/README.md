# Load generation

Ported from the course repo (`cse453-au25/`) so the Lab 2 load generator can drive the ESP32 server.

- `wrk2/`: the course's modified wrk2 (adds `-D const|exp` and the "Sent Requests/sec (Load)" line).
  Copied unchanged, minus the prebuilt object files and binaries.
- `workloads/`: the Lab 2 scripts. **One change:** request paths are relative (`"/get-detail?..."`
  instead of `url .. "/get-detail?..."`). The course wrk2 sets `url` to the full URL, which puts
  `GET http://host/...` on the request line. Go accepts that form, but the ESP's `esp_http_server`
  does not route it.
- `samples/`: the CSVs the scripts read via `./samples/...`. **Run wrk from this folder.**

## Setup (WSL2 / Ubuntu)

```bash
sudo apt update
sudo apt install -y build-essential libssl-dev zlib1g-dev unzip luarocks lua5.1 liblua5.1-0-dev
sudo luarocks --lua-version=5.1 install luasocket   # the scripts require("socket")

cd /mnt/c/Users/aleff/Desktop/college/cse553/553-final/load-generation/wrk2
make clean && make
```

## Reaching the ESPs from WSL

WSL (mirrored networking) can't see the hotspot subnet, but it shares `127.0.0.1` with Windows.
`esp-forward.ps1` makes Windows forward one local port per node (the IPs are the static ones from
`esp32/src/config.h`):

| Node | From WSL | Forwards to |
|---|---|---|
| N | `127.0.0.1:1800N` | `192.168.137.10N:80` |

```powershell
# Administrator PowerShell, in this folder (-ExecutionPolicy Bypass applies to this run only)
powershell -ExecutionPolicy Bypass -File .\esp-forward.ps1 add      # nodes 1..5; or: add -Nodes 1,2
powershell -ExecutionPolicy Bypass -File .\esp-forward.ps1 status   # rules + /ping on each port
```

**Persistent changes and how to undo them:**

| Change | Persists in | Undo |
|---|---|---|
| port forwards 1800N | registry (via `netsh`), survives reboot | `...esp-forward.ps1 remove` (admin), or `netsh interface portproxy delete v4tov4 listenaddress=127.0.0.1 listenport=18001` per port; `netsh interface portproxy show all` should then be empty |
| WSL mirrored networking | `C:\Users\aleff\.wslconfig` | delete the file (or its `networkingMode=mirrored` line), then `wsl --shutdown` |
| ESP static IPs | `esp32/src/config.h` (`#define USE_STATIC_IP`) | comment it out and reflash |

The forwards listen on 127.0.0.1 only (not visible on the network), so no firewall rules are added.
Windows relays each request, which adds a small latency; measure it once (forwarded `/ping` from WSL
vs direct `/ping` from Windows) and report it.

## Run

```bash
cd /mnt/c/Users/aleff/Desktop/college/cse553/553-final/load-generation
ESP=127.0.0.1:18001   # node 1

curl -s http://$ESP/reset-stats
./wrk2/wrk -D exp -t 2 -c 4 -d 30s -R 20 -L -s workloads/simple-detail.lua http://$ESP
curl -s http://$ESP/stats
```

Keep `-c` at or below the socket limit the ESP prints at boot.
Endpoints that need no script (`/`, `/ping`, `/cpu?iters=N`) can be targeted directly, e.g.
`./wrk2/wrk -D exp -t 2 -c 4 -d 30s -R 50 -L http://$ESP/ping`.

## Baseline script

`./baseline.sh` (in WSL) measures one node: hop overhead (Windows direct vs port forward vs WSL),
unloaded latency per endpoint, and a `/ping` load sweep. Results go to
`../results/baseline-<timestamp>/` with `summary.txt`/`summary.csv` (re-create with
`python3 summarize.py <folder>`). Options: `NODE`, `DUR`, `RATES`, `LOW_RATE`, `CONNS`,
`HOP=full|quick|none`, `HOP_N`, `ICMP_N` (see the script header). Rebuild wrk2 (`cd wrk2 && make`)
after pulling changes to it.

**Change to the course wrk2:** `time_us()` in `wrk2/src/wrk.c` uses `CLOCK_MONOTONIC` instead of
`gettimeofday()`. Under WSL2 the wall clock can step backwards when it resyncs with Windows, which
aborted wrk2 (`Assertion 'now > c->actual_latency_start[...]' failed`). Only time differences are
used, so measurements are unchanged.

## Load-latency curves (`curve.sh`), the Lab 2 method

`curve.sh` follows `cse453-au25/docs/lab2.md`:
- **Every load point is run `TRIALS` times (default 5)**: reset `/stats` -> 1 s pause (lets that connection free its slot) -> wrk2 for `DUR` (default 60 s,
  Lab 2's recommendation) -> save `/stats` from every board.
- **Picking the loads (search mode, the default):** start at `START` req/s and **double** until the load is
  overloaded (Lab 2: "a sharp rise in latency or a decrease in throughput": median p99 of its trials > 500 ms, or throughput < 90% of the load), then **bisect** between the last underloaded and the
  first overloaded load (3 steps, or until they are within 10%). `RATES="..."` runs fixed loads instead.
- **Results** (`curve_summary.py`, run automatically): `curve.png` = Lab 2's graph, **load** (the
  offered rate, wrk2 `-R`) vs **mean p99 with std-dev error bars**, with the 500 ms SLO line; `curve.txt` /
  `curve.csv` = the numbers per load, per-board service time, utilization and free memory; **MAX POINT** =
  Lab 2's max point, the highest throughput whose mean p99 stays under 500 ms (the number to
  compare). The knee (where latency starts to climb sharply) is read off the graph, as in Lab 2.
  wrk2's own "Sent Requests/sec" overcounts (it counts timer wake-ups, e.g. 527 for an offered 450 with
  449 completed), so it is listed as "wrk sent" but not plotted.
- **Bad trials:** dropped if a board rebooted or lost Wi-Fi, or nothing completed; kept with blank board
  columns if the board just didn't answer `/stats` (overload). **Stall trials** (p99 > 500 ms at full
  throughput while that load's median p99 is under 500 ms: the laptop hotspot stopped passing traffic
  for seconds) are excluded from the means, listed, and re-run once so the load keeps 5 trials.
- **Link check** at the start, per board: 0 of 10 pings lost and `/ping` p90 <= 100 ms (the laptop's radio
  is shared between campus 5 GHz and the hotspot, so ~50 ms spikes are normal).

Settings (env): `WORKLOAD` (`ping`, `static`, `cpu:N`, `detail`, `review`, `reservation`, `mixed`),
`NODES` (`"1"` or `"1 2 3"`), `TARGET` (`direct` or `lb`), `DIST` (`exp` or `const`), `START`, `RATES`,
`TRIALS`, `DUR`, `CONNS` (per board, <= 10), `SLO_MS` (see the script header for all). With
`TARGET=direct` and N boards, one wrk2 thread is pinned to each board and loads are multiples of N.

Other views of finished curves (need `sudo apt install python3-matplotlib`):
```bash
python3 curve_summary.py --overlay ../results/curve-A ../results/curve-B -o ../results/overlay.png
python3 curve_summary.py --scaling ../results/curve-...-n1-... ../results/curve-...-n3-... -o ../results/scaling.png
python3 curve_summary.py --bottleneck ../results/curve-A   # print the table (curve.sh writes bottleneck.txt itself)
python3 curve_summary.py ../results/curve-A+../results/curve-A-rerun         # -> curve-A-merged/
```
`--scaling` is Lab 2 assignment 3's result: max-point throughput vs number of boards, against ideal
linear scaling. `--bottleneck` is the counterpart of Lab 2 assignment 2 (see the test plan).
`A+B` pools a curve with a rerun of some of its loads (`RATES="400 450" ./curve.sh`): trials of the
same load are combined, each folder's drop rules applied on its own; output goes to `A-merged/`, and
`A+B` works anywhere a folder does (e.g. in `--overlay`). Raw result folders are never changed.

**Differences from Lab 2 to state in the write-up:** Lab 2 used `-t 3 -c 90`; an ESP holds at most
10 connections, so we use `CONNS` (4) per board (the ESP keeps at most 10 connections; 4 was the only count with no socket errors in `conns_check.sh`, and 4, 6 and 8 gave the same throughput and p99). Lab 2's request crossed frontend -> service -> cache over
gRPC; one ESP does all of it. Lab 2 ran on a wired cluster; the boards are on Wi-Fi.

## Test plan

Each line is one `curve.sh` run (in WSL, from `load-generation/`). At 1-minute runs a curve takes
~45 min (about 8 loads x 5 trials); `DUR=30s` halves that.

| # | Lab 2 counterpart | What it answers | Command | Status |
|---|---|---|---|---|
| C0 | - | connection count by measurement: largest count with no socket errors; same results across counts = client not the bottleneck | `./conns_check.sh` (~11 min) | done: 4 per board |
| S1 | - | network cost of each hop; ESP service time per endpoint | `./baseline.sh` | done (`baseline-20261212-211219`) |
| S2 | Assignment 1 | max point, constant arrivals (`simple-detail.lua`) | `WORKLOAD=detail DIST=const ./curve.sh` | done: 449 req/s |
| S2 | Assignment 1 | max point, exponential arrivals | `WORKLOAD=detail DIST=exp ./curve.sh`; loads 400/450 rerun (`RATES="400 450"`) and pooled with `A+B` | done: 447 req/s |
| B | Assignment 2 | bottleneck: which resource of the board runs out at the knee (Lab 2 split this by service, frontend vs detail; one ESP runs everything, so it is split by resource: core-1 CPU, core-0 CPU, memory) | automatic: every curve folder gets `bottleneck.txt` (no new runs) | done: core 1 (HTTP server) CPU |
| S3 | - (our own) | max out the ESP's CPU: how the max point falls as CPU work per request grows; check against the prediction 1 / (core-1 ms per request) | `WORKLOAD=static DUR=30s ./curve.sh`, then `WORKLOAD=cpu:200`, `cpu:1000`, `cpu:5000` (same `DUR`) | done (`queue-20261213-020753`): static 274, cpu:200 298, cpu:1000 99.5, cpu:5000 16.5 req/s |
| S4 | - (Lab 2 has `simple-mixed.lua` but grades `simple-detail.lua`) | max point for realistic traffic: writes, reservations, most-popular scans | `WORKLOAD=mixed ./curve.sh`; fill-in `WORKLOAD=mixed RATES="450 500"`, pooled with `A+B` | done: fill-in (`queue-20261214-131730` job 4) 450 -> 447.1 req/s, p99 212 ms, clean; max point ~447 once pooled with the first run (`curve_summary.py <old>+<fill-in>`, not yet done). The first run's 398 was low because of an unrecovered board |
| M0 | - | boards 2-5 behave like board 1 | flash `NODE_NUM` 2..5; `NODE=<n> ./baseline.sh` (full hop, same as board 1), one board at a time | done 2026-12-13: all 5 alike (svc within 0.02 ms; 396 req/s at R400). Board 3 re-run after a link stall left 27 KB unfreed (replugged) |
| M1 | Assignment 3 (replicas) | scaling with no load balancer (wrk2 splits the load evenly, one thread pinned to each board: an ideal, zero-cost balancer). Boards loaded in parallel within a curve; curves run one after another. Two workloads: static (Wi-Fi-bound on one board, 274) and `cpu:200` (core-1-CPU-bound, 298); 1-board points are S3's | `./queue.sh` (8 curves: both workloads x 5, 3, 2, 4 boards, `DUR=30s`, `START` = 50 x boards); then `--scaling` | **daytime curves 2026-12-14** (`queue-20261214-131730`; uncontrolled: laptop standby, network restart): static 2/3/4/5 boards 450 / 150 / 600 / 250 req/s (mean rule; 3 and 5 boards fail it on rare 15-25 s stalls while the median passes ~411 / ~375), cpu:200 550 / 600 / 1000 / 625. Each is checked on the night of 2026-12-14 (3 trials at X and 1.25 X); a mismatch gets a full curve. The 2026-12-13 first try is superseded |
| C1 | - | why is the cluster worse than one board? The same total load (100, 180, 250 req/s) on 1, 2 and 5 boards, back to back: if 1 board is fine at 250 and more boards are worse, the penalty comes from the number of boards transmitting (Wi-Fi contention / the hotspot), not from the traffic; if 1 board also fails, conditions changed since S3 | `WORKLOAD=static DUR=30s TRIALS=3 RATES="100 180 250" NODES=<1 / "1 2" / "1 2 3 4 5"> ./curve.sh` (first 3 queue jobs) | done 2026-12-14: the same total load passes on 1, 2 and 5 boards (250 -> 247-248 req/s, p99 110-155 ms); occasional 10-23 s stalls (2 and 5 boards). The board count is not the cause of the 2026-12-13 collapse: that run was in laptop standby (see M1) |
| ~~M2~~ | Assignment 3 (replicas) | scaling through nginx on the laptop | `lb\lb.ps1` (kept, unused) | **dropped 2026-12-13**: it mostly measures a proxy on the laptop, not the cluster. If revived: `lb.ps1` sets no per-board connection cap (add `max_conns=4`), or nginx can exceed the board's 10 sockets |
| V | Lab 2 itself | the same workloads on the Lab 2 Kubernetes VM (teammate): detail at Lab 2's and the ESP's connection counts, static, `/cpu` (needs a `/cpu` handler in the Lab 2 frontend), mixed, frontend replicas 1-5 | `../docs/lab2-vm-comparison.md` | planned |
| F1 | Lab 2's frontend + services | **future:** one ESP as frontend forwarding to 3 backend ESPs, one service each (detail / review / reservation; no sharding needed). Compare with one ESP: light work (mixed; predicted slower: the frontend does HTTP twice, 3x the air time, single-threaded server blocks on each backend round trip) vs heavy backend work (predicted speedup toward 3x) | needs a firmware forward mode (ideally non-blocking); not built | planned |

If short on time, cut in this order: `cpu:5000`, M1's 4-board curves, S4.

**Queue 2026-12-14 daytime (`queue-20261214-131730`, stopped by hand in job 13):** C1, the S4
fill-in, M1 (static and cpu:200 on 5, 3, 2, 4 boards). Results in the M1 row; conditions were not
controlled (laptop standby until 16:25, afternoon vs evening, board uptime, a network restart by another
program at 18:30 that ruined job 13), so the next queue checks them.

**Overnight queue (2026-12-14/15), in `queue.sh` `JOBS`:** static and cpu:200 on 1 board (full curves,
same night), then a ballpark check of every result taken in uncontrolled conditions: S3 cpu:1000 (100)
and cpu:5000 (16), and the 8 M1 curves of 2026-12-14. A check runs 3 trials at the old max point X
and at 1.25 X: MATCH (X holds) if X is underloaded and 1.25 X overloaded, by the search's rule;
otherwise the full curve is run right away. ~2.5 h if everything matches, ~7 h if nothing does.
Before starting: laptop screen timeout Never (a blank screen saver without the lock is fine: screen-off
puts this laptop in Modern Standby), hotspot restarted, nothing else using the network (browser, sync,
VPN/Cloudflare), Windows -> board ping median under 10 ms.

**Unattended:** `./queue.sh` runs the jobs in its `JOBS` list in order (earlier lists are kept there as
comments):
1. preflight: reboots every board the jobs use (clean memory; proves the firmware has `/reboot`) and
   checks each port answers with the right `X-Node` (catches a wrong `NODE_NUM`); stops if not;
2. a 5 s smoke test of every job (10 req/s per board); any failure stops the queue;
3. the jobs. Before every curve the job's boards are rebooted and the queue waits until all are back
   at idle memory (same fresh state for every curve, and no start-up failure on a board still
   recovering from the previous job); a failed curve is retried after 1 min, up to 3 tries, then
   skipped. Each board preparation has its own `...-prep.log`.
Log: `results/queue-<stamp>/queue.log`, plus one full log per run beside it (board problems inside a
run are only in that run's log).

Before every trial, all boards must be back at idle memory (>= 140 KB free). Since 2026-12-13 the
scripts never run on a board that isn't (they used to give up after 120 s and measure a degraded board:
see the S3/S4 corrections below). A board that answers but stays stuck for 120 s is rebooted with
`GET /reboot` (firmware endpoint added 2026-12-13; at most 2 reboots per wait); its fresh `/stats` is
saved as `R<load>/t<k>.pre.node<N>.stats.json` so the summary doesn't take the reboot for a crash, the
reboot is listed in `reboots.txt` and in `curve.txt`, and detail/mixed tables are seeded again. A board
that doesn't answer (or old firmware) gets `NEEDS ATTENTION: node N ... replug it` (repeated every
5 min); the run continues by itself once it is replugged.

**Findings so far (board 1, `simple-detail.lua`, 4 connections):**
- Max point 449 req/s (constant arrivals) and 447 req/s (exponential); both overload at 500 and
  top out at ~515-520 req/s. Exponential arrivals cost latency at light load (p99 139-204 ms vs
  69-159 ms) but, on this board, not throughput.
- Bottleneck (B): core 1, which runs the HTTP server, does ~2 ms of work per request
  (parsing, the Welp handler ~0.9 ms, the send), so it saturates near 1 / 2 ms = 500 req/s; its CPU
  use reaches 0.83-0.89 at the max point and ~0.95 (the idle-hook ceiling) past it. Core 0 (Wi-Fi,
  TCP/IP) stays ~0.6. Free memory falls to ~1 KB past the knee: that is the backlog queuing in front
  of core 1, the symptom, as Lab 2's growing queue is in front of the bottleneck service.
- The CPU readings are a snapshot of the last second before `/stats` was read (the firmware keeps
  1 s windows), not a run average; readings under 5% (board already idle) are skipped.
- The exponential curve's first 400 req/s run had one trial at 305 req/s (a link stall that kept p99
  under 500 ms); the rerun of 400/450 gave 396 and 447 req/s, so the pooled curve is used.
- S3 prediction: `/cpu?iters=200` costs ~1.5 ms more than `/ping` (S1), ~7.5 µs per iteration, so
  max point ≈ 1 / (2 ms + 7.5 µs x N): ~285 req/s for 200, ~105 for 1000, ~25 for 5000.

**S3 / S4 results (2026-12-13, exponential arrivals; plots `results/s3-cpu-and-static.png`,
`results/detail-vs-mixed.png`):**

| curve | handler ms/req | max point (req/s) | predicted | what limits it (bottleneck.txt) |
|---|---|---|---|---|
| detail | 0.9 | 447 | ~500 | core-1 CPU (0.89 at max point) |
| cpu:200 | 2.2 | 298 | 285-310 | core-1 CPU (0.92 at max point) |
| cpu:1000 | 8.2 | 99.5 | ~105 | core-1 CPU (1.00 at 112 req/s); core 0 ~0.1 |
| cpu:5000 | 38 | 16.5 | ~25 | the SLO: the board can serve ~26 req/s (25.2 at 25), but with 38 ms requests queueing pushes p99 past 500 ms at ~65% utilization |
| static (`/`, 1.3 KB) | 0.7 | 274 | - | Wi-Fi link: both cores at ~0.5 and 50 KB free at the max point, but handler time (which includes the send) jumps 1.25 -> 4 -> 42 ms past it; throughput collapses to 7-43 req/s at 400 and the board stops answering for 7-43 s |
| mixed | 0.84-0.93 per endpoint | 398 (provisional, see corrections) | - | core-1 CPU (0.81 at 400, 0.90 past it); every endpoint costs ~0.9 ms, so the mix behaves like detail |

- Small responses are CPU-bound (core 1, the HTTP server); the 1.3 KB static page is Wi-Fi-bound at
  ~275 req/s (~3 Mbit/s of responses over the laptop's shared 2.4 GHz hotspot).
- Mixed: ~10% of its requests are `get-reservation` without `restaurant_name`, which Lab 2's frontend
  and the board both answer 400 (counted as non-2xx); they cost the same ~0.9 ms as the others.
- Low-load p99 differs between sessions (detail-exp 139-161 ms at 100-200 req/s last night, mixed
  81-89 ms tonight): at light load p99 is set by the Wi-Fi link, not the board. Compare max points,
  not low-load latency, across sessions.
- Stall rule check: Mixed R500: a trial first flagged as a stall went back into the means when the
  re-run moved the median over the SLO (that load is overloaded); the rule corrects itself near the knee.

**Corrections (found 2026-12-13 in the queue's per-run logs):** the old scripts ran trials on a board
whose free memory hadn't returned to idle after an overload ("not recovered after 120 s; continuing").
A degraded board can only make a load look worse, so every load that passed stands and no max point
is too high; a load just above a max point may have failed because of the board.
- static: none affected. cpu:200: 350 t4-5 and all of 325 (clean 350 trials were deeply overloaded,
  p99 9-16 s, so the max point 298 stands). cpu:1000: 25 t1-2, 112 t3-5 (same as the clean trials;
  99.5 stands).
- cpu:5000: all of 25 and 12. The max point 16.5 stands (16 and 18 clean), but the R12 t4/t6 stalls
  were on a degraded board: **not** evidence of real link stalls (an earlier note said they were).
- mixed: 500 t3-5 and all of 450. 398 is provisional; the overnight fill-in re-measures 450 and 500.
- detail (run by hand, no logs): saved memory readings put the only affected trials in overloaded
  loads (500/550) or at loads that passed; 447/449 stand.

Before each session: rebuild wrk2 if it changed (`cd wrk2 && make`), hotspot on, boards connected,
browser tabs closed.

**Load balancer (setup B; M2 dropped 2026-12-13, tooling kept).** Download nginx for Windows (stable zip from nginx.org), unzip it so that
`lb\nginx\nginx.exe` exists. `lb\lb.ps1 start -Nodes 1,3,5` writes the config (consistent hash on
`restaurant_name`, keep-alive to the boards) and starts nginx on `127.0.0.1:18080`; `status`; `stop`.
Nothing is installed. It runs on the same laptop as wrk2, so measure its cost (M2).

**Wi-Fi band setting.** Staying on campus 5 GHz (2.4 GHz-only campus Wi-Fi was too spotty). If you
changed the adapter's band settings earlier, restore them (Administrator PowerShell):
```powershell
Set-NetAdapterAdvancedProperty -Name "Wi-Fi" -DisplayName "Preferred Band" -DisplayValue "3. 5G first"
Set-NetAdapterAdvancedProperty -Name "Wi-Fi" -DisplayName "5G Wireless Mode" -DisplayValue "IEEE 802.11a/n/ac/ax"
Set-NetAdapterAdvancedProperty -Name "Wi-Fi" -DisplayName "Multi-Channel Concurrent" -DisplayValue "Enabled"
```
