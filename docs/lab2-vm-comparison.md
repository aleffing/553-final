# Lab 2 VM comparison runs (teammate handoff, 2026-12-14)

The ESP32 cluster has been measured with the Lab 2 method (wrk2 open loop, load vs p99, 500 ms SLO,
max point). This page lists the **matching runs on the Lab 2 Kubernetes VM**, what to change in the
Lab 2 code for them, and how to save results so our scripts can plot them next to the ESP curves.
The full ESP plan and status: `load-generation/README.md`, section "Test plan".

## Where the ESP side stands

All exponential arrivals unless noted. Max point = highest load whose **mean** p99 over the trials
stays <= 500 ms (Lab 2's definition).

| Workload | ESP setup | Max point (req/s) | Status |
|---|---|---|---|
| `simple-detail.lua`, const | 1 board | 449 | final |
| `simple-detail.lua`, exp | 1 board | 447 | final |
| `simple-mixed.lua` | 1 board | 447 | final (clean run of 2026-12-14) |
| static `/` (the Lab 2 `static/index.html`, 1.3 KB) | 1 board | 278 (median 322) | final, 2026-12-15 |
| `/cpu?iters=200` | 1 board | 310 (median 298) | final, 2026-12-15 |
| `/cpu?iters=1000` | 1 board | 99.5 | final, re-checked 2026-12-15 |
| `/cpu?iters=5000` | 1 board | 16.5 | final, re-checked 2026-12-15 |
| static, scaling | 2 / 3 / 4 / 5 boards | 498 / 596 / 594 / 248 (median 498 / 741 / 595 / 497) | final, 2026-12-15 |
| cpu:200, scaling | 2 / 3 / 4 / 5 boards | 496 / 893 / 396 / 926 (median 496 / 892 / 1088 / 927) | final, 2026-12-15 |
| `simple-detail.lua`, frontend + services (F1) | 1 frontend + 3 backend boards | none passes; 25 is already over | final, 2026-12-15 |
| `/cpu?iters=5000`, frontend + services (F1) | 1 frontend + 3 backend boards | 20.6 (median 20.6) | final, 2026-12-15 |

"Median" = the same limit applied to the median p99 of the trials instead of the mean. One stalled trial in five can sink
the mean, as on cpu:200 with 4 boards. Please keep every trial's output, so both can be computed for the VM too.

What limits a board:
- **Small responses** (detail, mixed, cpu): core 1's CPU, which runs the HTTP server, at ~2 ms of
  work per request.
- **The 1.3 KB static page:** the shared 2.4 GHz Wi-Fi link.

Scaling is far from linear. The boards share one laptop hotspot radio.

## What to run on the VM

Use the **Lab 2 version** of the Welp code (in-memory services, as in Lab 1/2), not the Lab 3
version with cache and database: the ESP port mirrors Lab 1/2. In the course repo that is the state
at the `lab2-assignment2` merge (`8747a30`), or your own Lab 2 submission. Keep Lab 2's setup
(`isolcpus=0-2`, wrk2 under `taskset -c 0-2`, frontend at `http://10.96.88.88:8080`).

| # | Test | Lab 2 code change | wrk2 settings | Answers |
|---|---|---|---|---|
| V0 | Record the setup: VM vCPUs and RAM, cloud instance type and $/hour, pod CPU requests/limits (`manifests/*.yaml`), `kubectl get pods -o wide` | none | - | cost and hardware for the comparison |
| V1 | `simple-detail.lua`, const and exp, 1 replica each | none | Lab 2's: `-t 3 -c 90 -d 1m` | Lab 2 assignment 1. **If you still have your Lab 2 numbers, just send those max points** |
| V2 | `simple-detail.lua`, exp, ESP settings | none | `-t 1 -c 4 -d 1m` | does the ESP's 4-connection limit change the VM's result? If V2 ≈ V1, the comparison is fair as is |
| V3 | static `/`, exp | none (the frontend already serves `static/`) | `-t 1 -c 4 -d 30s`, no `-s` | same page as the ESP's static workload |
| V4 | `/cpu?iters=200`, `1000`, `5000`, exp | **add `/cpu`** (below), rebuild and push the image, redeploy | `-t 1 -c 4 -d 30s` | CPU cost per request: ESP ≈ 2 ms + 7.5 µs × iters |
| V5 | `simple-mixed.lua`, exp | none | `-t 1 -c 4 -d 1m` | the most realistic mix |
| V6 | scaling: frontend replicas 1–5, static and cpu:200, exp | `/cpu` from V4 | `-t 3 -c 4N -d 30s` (N = replicas) | counterpart of the ESP board-count scaling (Lab 2 assignment 3) |

V6 notes:
- Scale with `kubectl scale deployment frontend --replicas=N`. Wait until all pods are `Running`.
- Static and `/cpu` are served by the frontend alone, so replicas need no shared state.
  **Don't scale `detail`:** its in-memory table would split across replicas. The ESP side has the
  same problem, which is why detail and mixed run on one board only.
- kube-proxy balances **per connection**. With 4 connections per replica the split is uneven, so
  keep at least 4 per replica.
- Note how many vCPUs the replicas share. Once N passes the free cores, the result is about the VM,
  not Kubernetes.

Priority if short on time: V0, V2, V3, V4 (cpu:200 at least), then V6, V5, then the remaining V4
loads. Skip V1 if you have the Lab 2 numbers.

## How to run a curve (same rules as the ESP's `curve.sh`)

- **5 trials per load**; 1 min runs for detail and mixed, 30 s for static and cpu.
- **Finding the loads:** start low and double. A load is **overloaded** if the median p99 of its
  trials is > 500 ms, or its throughput is < 90% of the load. Then bisect between the last good load
  and the first overloaded one, 3 steps or until they are within 10% of each other.
- Save the full wrk2 `-L` output of each trial in `R<load>/t<k>.txt`:

```bash
# on the VM, from the course repo (its wrk2 and workloads/lab2 scripts)
WL=static; DIST=exp; T=1; C=4; DUR=30s; URL=http://10.96.88.88:8080/; SCRIPT=
# detail: WL=detail; SCRIPT=./workloads/lab2/simple-detail.lua; URL=http://10.96.88.88:8080; DUR=1m
# cpu:    WL=cpu200; URL='http://10.96.88.88:8080/cpu?iters=200'
OUT=~/vm-results/vm-$WL-r1-$DIST-c$C        # r<replicas>
for R in 500 1000 2000 4000; do             # the loads of this pass
  mkdir -p "$OUT/R$R"
  for k in 1 2 3 4 5; do
    taskset -c 0-2 ./wrk2/wrk -D $DIST -t $T -c $C -d $DUR -R $R -L ${SCRIPT:+-s $SCRIPT} "$URL" > "$OUT/R$R/t$k.txt"
    grep -E '^ *99.000%|Requests/sec' "$OUT/R$R/t$k.txt" | tr '\n' ' '; echo " <- R$R t$k"
    sleep 2
  done
done
```

Then, with Python and matplotlib, from `load-generation/` in this repo:

```bash
python3 curve_summary.py ~/vm-results/vm-static-r1-exp-c4      # -> curve.txt, curve.csv, curve.png and the MAX POINT
python3 curve_summary.py --overlay ~/vm-results/vm-static-r1-exp-c4 ../results/curve-static-n1-direct-exp-<stamp> -o static-vm-vs-esp.png
```

- The ESP result folders (`results/`) are not in git (large); ask for the ones to overlay.
- The board columns stay empty for VM folders. That's expected: they come from the ESP's `/stats`.
- `--scaling` needs the board stats, so for V6 just send the max point per replica count.
  We will make the plot.

## Adding `/cpu` to the Lab 2 frontend (V4, V6)

This is the same work as the ESP's handler (`esp32/src/main.cpp`, `burnCpu`): FNV-1a over a 256-byte
buffer, `iters` times, capped at 20000. In `services/frontend.go`, add the route in `Run()` next to
the others, then the handler (`strconv` and `fmt` are already imported):

```go
http.HandleFunc("/cpu", s.cpuHandler)
```

```go
var burnBuf = func() (b [256]byte) { // same contents as the ESP's g_burn_buf
	for i := range b {
		b[i] = byte(i*31 + 7)
	}
	return
}()

// cpuHandler: deterministic CPU work, same as the ESP's /cpu (FNV-1a over 256 B, iters times).
func (s *Frontend) cpuHandler(w http.ResponseWriter, r *http.Request) {
	iters := 200
	if v, err := strconv.Atoi(r.URL.Query().Get("iters")); err == nil && v > 0 {
		iters = v
	}
	if iters > 20000 {
		iters = 20000
	}
	h := uint32(2166136261)
	for i := 0; i < iters; i++ {
		for j := 0; j < 256; j++ {
			h ^= uint32(burnBuf[j] ^ byte(i))
			h *= 16777619
		}
	}
	w.Header().Set("Content-Type", "application/json")
	fmt.Fprintf(w, "{\"iters\":%d,\"hash\":%d}\n", iters, h)
}
```

Rebuild and redeploy as in Lab 1:
- `sudo bash scripts/build_image.sh -u <user> -t <tag>`
- set that tag in `manifests/frontend-deployment.yaml`
- `kubectl apply -f manifests/`

Check with `curl 'http://10.96.88.88:8080/cpu?iters=200'`. It must return
`{"iters":200,"hash":2325779397}`, the same as the ESP: that proves it is the same work.
This snippet was compiled and checked against a C copy of the ESP code.

## What to send back

1. The result folders (`R*/t*.txt`), or at least the `curve.txt` of each.
2. V0: VM specs, instance type and price, pod CPU limits.
3. Anything that differed from the settings above: threads, connections, duration, code version.

## Differences to state in the write-up

- **Connections:** Lab 2 used `-c 90`. An ESP holds at most 10 connections, so the ESP runs use 4
  per board. V2 measures what this costs the VM.
- **Request path:** in Lab 2 a request crosses frontend → service over gRPC. One ESP does
  everything in one process. The F1 runs have Lab 2's layout (one frontend board, one board per service), but over
  plain HTTP and Wi-Fi.
- **Network:** the VM is wired or local. The boards are on a laptop's Wi-Fi hotspot, and that link
  is the static workload's bottleneck.
- **Request path format:** the ESP needs origin-form paths, so our copies of the Lua scripts use
  `"/get-detail?..."` instead of `url .. "/get-detail?..."`. On the VM use the course's own
  `workloads/lab2/` scripts; the requests are otherwise identical.
