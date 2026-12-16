# ESP32 wimpy-cluster project (CSE 553 final): handoff notes

## Project in one paragraph

We host a small Welp-style web service on a cluster of 3–5 ESP32-S3 boards and measure it the same
way as Lab 2 (wrk2 open-loop load, load vs p99 latency, knee/max point, bottleneck analysis, scaling).
Goal: compare a "wimpy node" cluster with the Lab 2 Kubernetes setup and commercial cloud hosting for
lightweight workloads. Constraints: real hardware only (no simulation), no new hardware purchases,
stay close to the previous labs so results are comparable.

## Repo layout (on the Windows laptop)

- `~/Desktop/college/cse553/553-final/cse453-au25/`: course lab repo (Welp microservices, Lab 1/2).
  Relevant files: `workloads/lab2/simple-detail.lua`, frontend get/post-detail handlers,
  `services/detail.go`, `scripts/plot_graph.py`, `scripts/plot_latency.py`, `scripts/parse_logs.py`,
  and `wrk2/` (a **modified** wrk2: `-D const|exp` and the "Sent Requests/sec (Load)" line are
  course additions; build this one, not upstream wrk2).
- `~/Desktop/college/cse553/553-final/esp32/`: PlatformIO project for the ESP32 server (`src/main.cpp`).

## Hardware and network

- Boards: ESP32-S3 N16R8 (16 MB flash, 8 MB PSRAM, 512 KB internal SRAM), Arduino framework via PlatformIO.
- **PSRAM:** the proposal says 512 KB; the code keeps all data in internal SRAM. Recommended: remove
  `-DBOARD_HAS_PSRAM` from `build_flags` for the main experiments (verify `ESP.getPsramSize()` == 0;
  untested), and mention PSRAM in the write-up.
- Network: Windows Mobile Hotspot on the laptop, **must be 2.4 GHz** (ESP32 is 2.4 GHz only), WPA2.
  Subnet 192.168.137.0/24, gateway 192.168.137.1. Node 1 currently at 192.168.137.57 (DHCP).
  Plan: static IPs .101–.105 via `USE_STATIC_IP` in main.cpp, matching `NODE_ID`.
- Laptop-as-hotspot means wrk2 -> ESP crosses the air once. ESP-to-ESP traffic still goes ESP -> laptop -> ESP.
- Load generator: wrk2 must run in **WSL2** (doesn't build natively on Windows). Check WSL can reach the
  ESP (`curl http://192.168.137.57/ping`); if not, set `networkingMode=mirrored` in `.wslconfig`.
  Compare `ping` RTT from PowerShell vs WSL and note any NAT overhead.

## ESP server (src/main.cpp): current state, working on node 1

Uses ESP-IDF `esp_http_server` (single-threaded, so each ESP is a single-server queue).
Endpoints (all GET):

- `/` static ~1 KB HTML (workload 1) · `/ping` tiny response (network baseline)
- `/post-detail?restaurant_name=&location=&style=&capacity=` and `/get-detail?restaurant_name=`
  (workload 2, mirrors Lab 1 JSON; in-memory table of 128 entries in SRAM, update-in-place, empty on reboot)
- `/cpu?iters=N` FNV-1a busywork over 256 B, N times (workload 3; cost linear in N, capped at 20000)
- `/stats` JSON: per-endpoint count/errors/mean+max service time, per-core CPU util (idle-hook
  estimate, self-calibrating; leave idle ~5 s after boot), internal heap free/min/largest, RSSI, conns
- `/reset-stats`
- `/reboot` (added 2026-12-13): software restart; the scripts call it when a board's free memory stays
  stuck below idle after an overload (load-generation/lib.sh `wait_recovered`)
  Design choices: Wi-Fi power save off; httpd pinned to core 1; TCP_NODELAY on each socket (avoids
  Nagle + delayed-ACK stalls); max_open_sockets 10 with fallback to 7; LRU purge; `X-Node` header on
  every response. Stats overhead is ~1–2 µs/request (fixed); don't poll `/stats` during a run.
  Code has NOT been compiled in the cloud sandbox but builds and runs on the user's machine.
  **User preference: don't change the code without asking first.**

## Observations so far (node 1, a few cold curl requests)

- All endpoints work. Website search returns 404 for restaurants not posted since boot (expected:
  list on the page is static text). Seed restaurants with post-detail before get-heavy runs.
- Idle: CPU ~0%, internal heap free ~222 KB (min 200 KB after a few connections), RSSI -42 to -44 dBm.
- Service times surprisingly high: /ping ~2.5 ms, / ~3.4 ms, get/post-detail ~3.4 ms, /cpu?iters=200 ~4.0 ms.
  Likely the response-send path (lwIP/Wi-Fi) dominates; may be cold caches. **Verify under steady load.**
  If /ping stays ~2.5 ms, predicted max ≈ 400 req/s per ESP (μ = 1/S).
- Browser keeps connections open; close tabs before experiments.

## Experiment plan (~20 load-latency curves, not the full grid)

**Current plan, status and findings: `load-generation/README.md`, section "Test plan"** (supersedes
the table below where they differ; e.g. the bottleneck is core 1's CPU, not Wi-Fi; row 3 (nginx) was
dropped on 2026-12-13, and row 4 (ESP frontend -> backends) was done as F1 on 2026-12-15, Wi-Fi only; `F1_MODE` in config.h, code in frontend.cpp).
Matching runs on the Lab 2 Kubernetes VM (teammate): `docs/lab2-vm-comparison.md`.

| #   | Experiment                                                 | Setup                                                                       | Workloads           | Varies                  |
| --- | ---------------------------------------------------------- | --------------------------------------------------------------------------- | ------------------- | ----------------------- |
| 1   | Single-ESP baseline (Lab 2 comparison; Wi-Fi vs CPU bound) | 1 ESP, no LB                                                                | static, detail, cpu | const vs exp arrivals   |
| 2   | Scaling, zero LB overhead                                  | A: wrk2 threads target different ESPs (`thread.addr` in Lua `setup()`)      | static              | 1–5 ESPs                |
| 3   | Scaling with real LB                                       | B: nginx/HAProxy on a 2nd laptop, hash on `$arg_restaurant_name` (sharding) | detail              | 1–5 ESPs                |
| 4   | ESP frontend, Wi-Fi vs wired                               | C: frontend ESP forwards to backend ESPs; internal hop Wi-Fi then UART/SPI  | detail              | link type, 2–3 backends |

Priority if short on time: 1 and 2 are must-haves; drop CPU-heavy exp runs, then large sizes in 3,
then wired half of 4. Only setup C needs ESP-to-ESP communication (optional extra: replication).
Skip Bluetooth. ESP-NOW is a possible middle option for the internal hop.

Per trial: `curl /reset-stats` -> run wrk2 -> `curl /stats`, save both. 5 trials per point, std-dev
error bars, double the load then bisect toward the knee (Lab 2 method). Keep wrk2 `-c` at or below the
socket limit printed at boot (start ~4–6 per ESP, `-t 2`). Record wrk2 socket errors/non-2xx.
Example: `./wrk2/wrk -D const -t 2 -c 6 -d30s http://192.168.137.57/ping -R 50 -L`

## Metrics

wrk2 (primary): load vs p99 (and p50), throughput, errors. Board (`/stats`): service time S
(-> μ = 1/S, check with Little's Law U = λ·S), CPU util, heap, RSSI. Decide Wi-Fi vs CPU bound by
comparing knees across workloads and CPU util at the knee. Cost/efficiency: req/s per $ and per W
(datasheet current estimates, labelled as estimates). Optional: show stats overhead is negligible by
one run with tracking disabled. Related work: FAWN (Fast Array of Wimpy Nodes).

## Immediate next steps

1. Install WSL2 + build the course `wrk2/`; confirm WSL reaches the ESP.
2. Read `simple-detail.lua` and the lab frontend/detail code; align ESP responses/status codes if needed.
3. Low-load wrk2 run on `/ping`; check whether service time stays ~2.5 ms.
4. Set static IP + decide on PSRAM; then start experiment 1.
