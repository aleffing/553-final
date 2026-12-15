#!/usr/bin/env python3
"""Summarize a baseline results folder:  python3 summarize.py ../results/baseline-<stamp>

Writes summary.txt and summary.csv into that folder and prints summary.txt.
"""
import csv, json, re, statistics, sys
from pathlib import Path

UNIT_MS = {"us": 1e-3, "ms": 1.0, "s": 1e3, "m": 60e3, "h": 3600e3}


def pct(xs, p):
    xs = sorted(xs)
    return xs[min(len(xs) - 1, int(round(p / 100 * (len(xs) - 1))))] if xs else float("nan")


def parse_wrk(path):
    """Fields from course-wrk2 output (-L)."""
    t = path.read_text(errors="replace")
    out = {}
    for p, v, u in re.findall(r"^\s*(\d+\.\d+)%\s+([\d.]+)(us|ms|s|m|h)\s*$", t, re.M):
        out.setdefault(f"p{float(p):g}", float(v) * UNIT_MS[u])  # first block = recorded latency
    m = re.search(r"Requests/sec \(Throughput\):\s*([\d.]+)", t); out["thr"] = float(m[1]) if m else None
    m = re.search(r"Requests/sec \(Load\):\s*([\d.]+)", t); out["sent"] = float(m[1]) if m else None
    m = re.search(r"(\d+) (?:completed )?requests in", t); out["n"] = int(m[1]) if m else None
    m = re.search(r"Non-2xx or 3xx responses:\s*(\d+)", t); out["non2xx"] = int(m[1]) if m else 0
    m = re.search(r"Socket errors: connect (\d+), read (\d+), write (\d+), timeout (\d+)", t)
    out["sockerr"] = sum(map(int, m.groups())) if m else 0
    return out


def parse_stats(path):
    """Requests seen by the ESP and their mean service time (count-weighted over endpoints)."""
    try:
        s = json.loads(path.read_text())
    except (OSError, ValueError):
        return {}
    eps = [e for e in s.get("endpoints", {}).values() if e["count"]]
    n = sum(e["count"] for e in eps)
    svc = sum(e["count"] * e["mean_service_us"] for e in eps) / n / 1000 if n else None
    return {"esp_n": n, "svc_ms": svc, "svc_max_ms": max((e["max_service_us"] for e in eps), default=0) / 1000,
            "cpu0": s.get("cpu_util", [None, None])[0], "cpu1": s.get("cpu_util", [None, None])[1],
            "rssi": s.get("rssi_dbm"),
            "heap": s.get("heap_free"), "window_s": s.get("window_s"),
            "boot": s.get("boot_count"), "disc": s.get("wifi_disconnects"), "reset": s.get("reset_reason"),
            # lowest free internal heap during this run (firmware with heap_min_window); older
            # firmware only has the since-boot minimum, which can carry over from earlier runs
            "min_kb": (s["heap_min_window"] if "heap_min_window" in s else s.get("heap_min_free", 0)) / 1024
                      if ("heap_min_window" in s or "heap_min_free" in s) else None,
            "min_since_boot": "heap_min_window" not in s}


def f(x, fmt="{:.2f}"):
    return "-" if x is None else fmt.format(x)


def main(root):
    root = Path(root)
    lines = []
    rows = [["section", "name", "n", "median_ms", "mean_ms", "p90_ms", "p99_ms", "min_ms", "max_ms"]]

    # Part 1: hop overhead
    lines += ["PART 1: hop overhead, /ping over one keep-alive connection (ms, first request dropped)",
              f"{'path':28}{'n':>5}{'median':>9}{'mean':>9}{'p90':>9}{'p99':>9}{'min':>9}{'max':>9}"]
    med = {}
    for key, name in [("A_win_direct", "A Windows -> ESP"), ("B_win_forward", "B Windows -> forward"),
                      ("C_wsl_forward", "C WSL -> forward")]:
        p = root / "hop" / f"{key}.txt"
        xs = [float(x) * 1000 for x in p.read_text().split()[1:]] if p.exists() else []
        if not xs:
            lines.append(f"{name:28}  (no data)"); continue
        med[key[0]] = statistics.median(xs)
        st = [statistics.median(xs), statistics.mean(xs), pct(xs, 90), pct(xs, 99), min(xs), max(xs)]
        lines.append(f"{name:28}{len(xs):5}" + "".join(f"{v:9.2f}" for v in st))
        rows.append(["hop", name, len(xs)] + [round(v, 3) for v in st])
    icmp = root / "hop" / "D_icmp.txt"
    if icmp.exists():
        itext = icmp.read_text(errors="replace")
        rtts = [0.5 if lt else float(v) for lt, v in re.findall(r"time(<?)=?(\d+)ms", itext)]
        m = re.search(r"Sent = (\d+), Received = (\d+), Lost = (\d+)", itext)
        if m:
            lines.append(f"ICMP: sent {m[1]}, received {m[2]}, lost {m[3]} "
                         f"({100 * int(m[3]) / max(int(m[1]), 1):.0f}% loss)")
        if rtts:
            lines.append(f"{'D ICMP ping (1 ms res.)':28}{len(rtts):5}{statistics.median(rtts):9.2f}"
                         f"{statistics.mean(rtts):9.2f}{pct(rtts, 90):9.2f}{pct(rtts, 99):9.2f}"
                         f"{min(rtts):9.2f}{max(rtts):9.2f}")
            rows.append(["hop", "D ICMP", len(rtts), statistics.median(rtts), statistics.mean(rtts),
                         pct(rtts, 90), pct(rtts, 99), min(rtts), max(rtts)])
    if {"A", "B", "C"} <= med.keys():
        lines.append(f"median overhead: forward (B-A) {med['B'] - med['A']:+.2f} ms, "
                     f"WSL boundary (C-B) {med['C'] - med['B']:+.2f} ms, total (C-A) {med['C'] - med['A']:+.2f} ms")

    # Part 2 and 3: wrk runs
    no_response = []

    def wrk_table(title, files, label):
        nonlocal lines
        lines += ["", title,
                  f"{label:14}{'sent/s':>8}{'thr/s':>8}{'p50':>8}{'p99':>8}{'non2xx':>7}{'sockerr':>8}"
                  f"{'ESP svc':>8}{'svc max':>8}{'U=X*S':>7}{'cpu1':>6}{'minKB':>7}{'n wrk/esp':>13}"]
        rows.append(["section", "name", "sent_per_s", "thr_per_s", "p50_ms", "p99_ms", "non2xx", "sock_err",
                     "esp_svc_ms", "esp_svc_max_ms", "util_XS", "cpu1", "min_free_kb", "n_wrk", "n_esp", "rssi_dbm"])
        for name, p in files:
            w, s = parse_wrk(p), parse_stats(p.with_suffix(".stats.json"))
            if w.get("thr") == 0 or w.get("n") == 0:  # nothing completed: wrk2's "0 ms" isn't a latency
                w["p50"] = w["p99"] = None
                no_response.append(f"{p.parent.name}/{name}")
            util = w["thr"] * s["svc_ms"] / 1000 if w.get("thr") and s.get("svc_ms") else None
            lines.append(f"{name:14}{f(w.get('sent'), '{:.1f}'):>8}{f(w.get('thr'), '{:.1f}'):>8}"
                         f"{f(w.get('p50')):>8}{f(w.get('p99')):>8}{w['non2xx']:7}{w['sockerr']:8}"
                         f"{f(s.get('svc_ms')):>8}{f(s.get('svc_max_ms')):>8}{f(util):>7}"
                         f"{f(s.get('cpu1')):>6}{f(s.get('min_kb'), '{:.0f}'):>7}"
                         f"{f(w.get('n'), '{}') + '/' + f(s.get('esp_n'), '{}'):>13}")
            rows.append([label, name, w.get("sent"), w.get("thr"), w.get("p50"), w.get("p99"), w["non2xx"],
                         w["sockerr"], s.get("svc_ms"), s.get("svc_max_ms"), util, s.get("cpu1"), s.get("min_kb"),
                         w.get("n"), s.get("esp_n"), s.get("rssi")])

    order = ["ping", "static", "cpu200", "detail", "review", "reservation"]
    eps = sorted((root / "endpoints").glob("*.txt"), key=lambda p: order.index(p.stem) if p.stem in order else 99)
    wrk_table("PART 2: unloaded per-endpoint latency (ms; ESP svc = service time measured on the board)",
              [(p.stem, p) for p in eps], "endpoint")
    sweep = sorted((root / "sweep").glob("exp-R*.txt"), key=lambda p: int(p.stem.split("R")[1]))
    wrk_table("PART 3: /ping load sweep, exponential arrivals (ms)", [(p.stem, p) for p in sweep], "run")

    before = parse_stats(root / "esp_stats_before.json")
    # Discard a run only on evidence: the ESP's reboot / Wi-Fi-drop counters changed since its previous
    # good /stats (then every run since that one is suspect). A missing /stats alone just means the
    # ESP didn't answer after the run (usually overload or out of memory): the wrk2 numbers stand.
    disturbed, no_stats, pending, last = [], [], [], before
    for p in sorted(root.glob("*/*.stats.json"), key=lambda q: q.stat().st_mtime):  # run order
        run = f"{p.parent.name}/{p.name.split('.')[0]}"
        s = parse_stats(p)
        if not s:
            no_stats.append(run); pending.append(run)
            continue
        if last and (s.get("boot"), s.get("disc")) != (last.get("boot"), last.get("disc")):
            disturbed += [f"{r}: boot_count {last.get('boot')}->{s.get('boot')}, wifi_disconnects "
                          f"{last.get('disc')}->{s.get('disc')} (reset: {s.get('reset')})" for r in pending + [run]]
        pending, last = [], s
    lines += ["", "HEALTH: " + ("OK, no reboots or Wi-Fi drops during the runs" if not disturbed else
                                "RUNS DISTURBED (reboot or Wi-Fi drop), discard these:\n  " + "\n  ".join(disturbed))]
    if no_response:
        lines.append("NO RESPONSES in " + ", ".join(no_response) + ": no request completed (ESP unresponsive); "
                     "discard these runs.")
    if no_stats:
        lines.append("NO ESP STATS for " + ", ".join(no_stats) + ": the ESP didn't answer /stats after the run "
                     "(usually overload / out of memory). Its wrk2 numbers are valid; the ESP columns are blank.")
    lines += [
              f"ESP at start: RSSI {before.get('rssi')} dBm, heap free {before.get('heap')} B, "
              f"boot #{before.get('boot')} (reset: {before.get('reset')}), Wi-Fi drops so far {before.get('disc')}",
              "U=X*S: throughput x mean service time (Little's law on the server) -> 1.0 means saturated.",
              "minKB: lowest free memory (internal heap) on the ESP during the run; near 0 = memory exhausted"
              + (" (this firmware reports only the since-boot minimum)" if before.get("min_since_boot") else "")
              + "."]

    text = "\n".join(lines)
    (root / "summary.txt").write_text(text + "\n")
    with open(root / "summary.csv", "w", newline="") as fh:
        csv.writer(fh).writerows(rows)
    print(text)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else ".")
