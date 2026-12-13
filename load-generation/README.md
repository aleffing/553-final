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
```
`--scaling` is Lab 2 assignment 3's result: max-point throughput vs number of boards, against ideal
linear scaling.

**Differences from Lab 2 to state in the write-up:** Lab 2 used `-t 3 -c 90`; an ESP holds at most
10 connections, so we use `CONNS` (4) per board (the ESP keeps at most 10 connections; 4 was the only count with no socket errors in `conns_check.sh`, and 4, 6 and 8 gave the same throughput and p99). Lab 2's request crossed frontend -> service -> cache over
gRPC; one ESP does all of it. Lab 2 ran on a wired cluster; the boards are on Wi-Fi.

## Test plan

Each line is one `curve.sh` run (in WSL, from `load-generation/`). At 1-minute runs a curve takes
~45 min (about 8 loads x 5 trials); `DUR=30s` halves that.

| # | Lab 2 counterpart | What it answers | Command |
|---|---|---|---|
| C0 | - | connection count by measurement: largest count with no socket errors; same results across counts = client not the bottleneck | `./conns_check.sh` (~11 min) |
| S1 | - | network cost of each hop; ESP service time per endpoint | `./baseline.sh` |
| S2 | Assignment 1 | max point, constant arrivals (`simple-detail.lua`) | `WORKLOAD=detail DIST=const ./curve.sh` |
| S2 | Assignment 1 | max point, exponential arrivals | `WORKLOAD=detail DIST=exp ./curve.sh` |
| S3 | Assignment 2 | bottleneck: Wi-Fi or CPU? (does the max point fall as CPU work grows?) | `WORKLOAD=static DUR=30s ./curve.sh`, then `WORKLOAD=cpu:200`, `cpu:1000`, `cpu:5000` |
| S4 | mixed workload | max point for the Lab 2 mix (`simple-mixed.lua`) | `WORKLOAD=mixed ./curve.sh` |
| M0 | - | boards 2-5 behave like board 1 | flash `NODE_NUM` 2..5; `NODE=<n> HOP=quick ./baseline.sh` |
| M1 | Assignment 3 (replicas) | scaling with no load balancer | `WORKLOAD=static DUR=30s NODES="1 2" START=50 ./curve.sh`, ... up to `NODES="1 2 3 4 5"`; then `--scaling` |
| M2 | Assignment 3 (replicas) | scaling through a real load balancer | `lb\lb.ps1 start -Nodes 1,2,3`; `WORKLOAD=detail NODES="1 2 3" TARGET=lb ./curve.sh`; first measure the LB's cost: `NODES="1" TARGET=lb` vs direct |

Before each session: rebuild wrk2 if it changed (`cd wrk2 && make`), hotspot on, boards connected,
browser tabs closed.

**Load balancer (setup B).** Download nginx for Windows (stable zip from nginx.org), unzip it so that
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
