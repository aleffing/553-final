#!/usr/bin/env python3
"""Summarize curve.sh results the Lab 2 way (cse453-au25/docs/lab2.md).

  python3 curve_summary.py <curve folder>...                 -> curve.txt/.csv/.png in each folder
  python3 curve_summary.py --overlay <folder>... [-o overlay.png] [--logy]
  python3 curve_summary.py --scaling <folder>... [-o scaling.png]   (one curve per board count)
  python3 curve_summary.py --decide <folder> <rate>          (used by curve.sh's search)

Lab 2 definitions: x = load (the offered rate, wrk2 -R; wrk2's "Sent Requests/sec" overcounts,
since it counts timer wake-ups, so it is reported but not plotted); y = 99th-percentile latency,
the mean of >= 5 trials with standard-deviation error bars; max point = the highest throughput
whose p99 stays under the 500 ms SLO. The knee (where latency starts to climb sharply) is read
off the graph.
A trial is dropped only if wrk2's output is incomplete, no request completed at all (board
unresponsive; wrk2 then reports p99 = 0), or a board rebooted / lost Wi-Fi
(boot_count / wifi_disconnects changed since its previous good /stats). A board that just didn't
answer /stats after a run (overload, out of memory) doesn't drop the trial: its wrk2 results are
kept and listed under NO BOARD STATS. A STALL trial (p99 > SLO at full throughput while that
load's median p99 is under the SLO: the laptop hotspot stopped passing traffic for seconds) is
excluded from the means and listed; curve.sh re-runs it. SLO_MS (env) changes the SLO.
"""
import argparse, csv, os, statistics, sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from summarize import parse_stats, parse_wrk  # noqa: E402

SLO_MS = float(os.environ.get("SLO_MS", 500))
SERIES = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", "#008a17", "#6a4ce2", "#ec4647"]
INK, INK_2, GRID = "#191919", "#666666", "#e6e6e6"


def mean_std(xs):
    xs = [x for x in xs if x is not None]
    if not xs:
        return None, None
    return statistics.mean(xs), statistics.pstdev(xs)  # population std, like np.std in plot_graph.py


def load_curve(folder):
    d = Path(folder)
    nodes = sorted((p.name.split(".")[1] for p in d.glob("start.node*.stats.json")), key=lambda n: int(n[4:]))
    last = {n: parse_stats(d / f"start.{n}.stats.json") for n in nodes}
    order_file = d / "order.txt"
    order = order_file.read_text().split() if order_file.exists() else \
        [f"{p.parent.name}/{p.stem}" for p in sorted(d.glob("R*/t*.txt"))]

    # A run is dropped only on evidence of a disturbance: wrk2 output incomplete, or a board's
    # reboot / Wi-Fi-drop counters changed. A board that just didn't answer /stats after a run
    # (overloaded or out of memory) is NOT a disturbance: that run keeps its wrk2 results, its
    # board-side numbers are missing. Counters are compared with the board's previous good /stats;
    # if they changed, every run since then is dropped (we can't tell which one was hit).
    records, bad, missing = [], {}, []
    pending = {n: [] for n in nodes}  # runs since the board's last good /stats
    for i, run in enumerate(order):  # chronological
        rdir, tname = run.split("/")
        wfile = d / rdir / f"{tname}.txt"
        w = parse_wrk(wfile) if wfile.exists() else {}
        per_node = {}
        for n in nodes:
            s = parse_stats(d / rdir / f"{tname}.{n}.stats.json")
            if not s:
                pending[n].append(i)
                missing.append(f"{run}: {n}")
                continue
            prev = last.get(n) or {}
            if prev and (s.get("boot"), s.get("disc")) != (prev.get("boot"), prev.get("disc")):
                why = (f"{n}: boot {prev.get('boot')}->{s.get('boot')}, "
                       f"Wi-Fi drops {prev.get('disc')}->{s.get('disc')}")
                for j in pending[n] + [i]:
                    bad.setdefault(j, why)
            pending[n] = []
            last[n] = s
            win = s.get("window_s") or 0
            per_node[n] = {"svc": s.get("svc_ms"), "n": s.get("esp_n"), "min_kb": s.get("min_kb"),
                           "util": (s["esp_n"] / win) * s["svc_ms"] / 1000 if win and s.get("svc_ms") else None}
        if w.get("p99") is None or w.get("thr") is None or w.get("sent") is None:
            bad.setdefault(i, "wrk2 output incomplete (aborted?)")
        elif w["thr"] == 0 or w.get("n") == 0:  # wrk2 then prints p99 = 0, which is not a latency
            bad.setdefault(i, f"no request completed ({w['sockerr']} socket errors): board unresponsive")
        records.append((run, int(rdir[1:]), w, per_node))

    valid, dropped = {}, []
    for i, (run, rate, w, per_node) in enumerate(records):
        if i in bad:
            dropped.append(f"{run}: {bad[i]}")
            continue
        valid.setdefault(rate, []).append((run, w, per_node))

    # Stall trials: a link stall (the laptop hotspot stops passing traffic for seconds) at a load the
    # board otherwise handles. Rule: p99 > SLO with full throughput (>= 95% of the offered load) while
    # the median p99 of that load's trials is under the SLO. They are an artifact of the test setup,
    # not of the board: excluded from the means/std and listed. (curve.sh re-runs them.)
    trials, stalls, stall_count = {}, [], {}
    for rate, ts in valid.items():
        med = statistics.median(w["p99"] for _, w, _ in ts)
        for run, w, per_node in ts:
            if w["p99"] > SLO_MS and w["thr"] >= 0.95 * rate and med <= SLO_MS:
                stalls.append(f"{run}: p99 {w['p99']:.0f} ms at full throughput {w['thr']:.1f} "
                              f"(this load's median p99 {med:.0f} ms)")
                stall_count[rate] = stall_count.get(rate, 0) + 1
            else:
                trials.setdefault(rate, []).append((w, per_node))

    points = []
    for rate in sorted(trials):
        ts = trials[rate]
        load, load_sd = mean_std([w["sent"] for w, _ in ts])
        thr, thr_sd = mean_std([w["thr"] for w, _ in ts])
        p50, p50_sd = mean_std([w.get("p50") for w, _ in ts])
        p99, p99_sd = mean_std([w["p99"] for w, _ in ts])
        points.append({
            "rate": rate, "trials": len(ts), "stalls": stall_count.get(rate, 0),
            "load": load, "load_sd": load_sd, "thr": thr, "thr_sd": thr_sd,
            "p50": p50, "p50_sd": p50_sd, "p99": p99, "p99_sd": p99_sd,
            "p99_median": statistics.median(w["p99"] for w, _ in ts),
            "thr_median": statistics.median(w["thr"] for w, _ in ts),
            "non2xx": sum(w["non2xx"] for w, _ in ts), "sockerr": sum(w["sockerr"] for w, _ in ts),
            "node_svc": {n: mean_std([pn[n]["svc"] for _, pn in ts if n in pn])[0] for n in nodes},
            "node_util": {n: mean_std([pn[n]["util"] for _, pn in ts if n in pn])[0] for n in nodes},
            "node_n": {n: mean_std([pn[n]["n"] for _, pn in ts if n in pn])[0] for n in nodes},
            "node_minkb": {n: min((pn[n]["min_kb"] for _, pn in ts if n in pn and pn[n]["min_kb"] is not None),
                                  default=None) for n in nodes}})
    # Lab 2: "max point refers to the maximum throughput that you can achieve under [the] tail latency
    # threshold" -> the highest THROUGHPUT among loads whose mean p99 is under the SLO (not the
    # highest load: an overloaded board can keep p99 low for the few requests it still completes).
    under = [p for p in points if p["p99"] <= SLO_MS]
    maxp = max(under, key=lambda p: p["thr"]) if under else None
    return {"name": d.name, "dir": d, "nodes": nodes, "points": points, "dropped": dropped,
            "stalls": stalls, "stall_count": stall_count, "missing": missing, "max": maxp}


def fmt(x, spec=".1f"):
    return "-" if x is None else format(x, spec)


def report(c):
    lines = [c["name"], f"  boards: {', '.join(c['nodes'])}",
             f"{'load':>6}{'ok':>7}{'thr':>9}{'+-':>7}{'p50':>9}{'p99':>10}{'+-':>9}"
             f"{'non2xx':>8}{'sockerr':>8}{'wrk sent':>10}   per board: svc ms / utilization / requests / min free KB"]
    for p in c["points"]:
        per = "  ".join(f"{n[4:]}:{fmt(p['node_svc'][n], '.2f')}/{fmt(p['node_util'][n], '.2f')}/"
                        f"{fmt(p['node_n'][n], '.0f')}/{fmt(p['node_minkb'][n], '.0f')}" for n in c["nodes"])
        ok = f"{p['trials']}" + (f"+{p['stalls']}s" if p["stalls"] else "")
        lines.append(f"{p['rate']:>6}{ok:>7}{fmt(p['thr']):>9}{fmt(p['thr_sd']):>7}"
                     f"{fmt(p['p50']):>9}{fmt(p['p99']):>10}{fmt(p['p99_sd']):>9}{p['non2xx']:>8}{p['sockerr']:>8}"
                     f"{fmt(p['load']):>10}   {per}")
    m = c["max"]
    lines.append(f"MAX POINT (highest throughput with mean p99 <= {SLO_MS:.0f} ms): " +
                 (f"load {m['rate']} req/s, throughput {m['thr']:.1f} req/s, p99 {m['p99']:.1f} ms"
                  if m else "no measured load stays under the SLO"))
    if c["dropped"]:
        lines.append("DROPPED TRIALS (board rebooted / lost Wi-Fi, or wrk2 failed; excluded):\n  "
                     + "\n  ".join(c["dropped"]))
    if c["missing"]:
        lines.append("NO BOARD STATS (board didn't answer /stats after the run, usually overload; "
                     "wrk2 results kept):\n  " + "\n  ".join(c["missing"]))
    if c["stalls"]:
        lines.append("STALL TRIALS (link stall at an otherwise healthy load; excluded from the means, shown as "
                     "'+Ns' in ok):\n  " + "\n  ".join(c["stalls"]))
    lines.append("load = offered rate (wrk2 -R); ok = trials in the means; wrk sent = wrk2's 'Sent Requests/sec',")
    lines.append("which overcounts (it counts timer wake-ups), so it is shown but not used;")
    lines.append("utilization = board req/s x mean service time (1.0 = saturated);")
    lines.append("min free KB = lowest free memory on the board over this load's trials (near 0 = memory exhausted)")
    return "\n".join(lines)


def write_csv(c):
    with open(c["dir"] / "curve.csv", "w", newline="") as fh:
        wr = csv.writer(fh)
        wr.writerow(["load_offered", "trials", "stall_trials_excluded", "wrk_sent_mean", "wrk_sent_std",
                     "thr_mean", "thr_std", "p50_mean", "p50_std",
                     "p99_mean", "p99_std", "non2xx", "sockerr"] +
                    [f"{n}_{k}" for n in c["nodes"] for k in ("svc_ms", "util", "requests", "min_free_kb")])
        for p in c["points"]:
            wr.writerow([p["rate"], p["trials"], p["stalls"], p["load"], p["load_sd"], p["thr"], p["thr_sd"], p["p50"],
                         p["p50_sd"], p["p99"], p["p99_sd"], p["non2xx"], p["sockerr"]] +
                        [p[f"node_{k}"][n] for n in c["nodes"] for k in ("svc", "util", "n", "minkb")])


def _pyplot():
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        return plt
    except ImportError:
        print("(no plot: install matplotlib with  sudo apt install python3-matplotlib)")
        return None


def _style(ax, title, xlabel, ylabel):
    ax.set_xlabel(xlabel, color=INK_2)
    ax.set_ylabel(ylabel, color=INK_2)
    ax.set_title(title, color=INK, fontsize=11)
    ax.grid(True, color=GRID, lw=0.8)
    ax.set_axisbelow(True)
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    for s in ("left", "bottom"):
        ax.spines[s].set_color(INK_2)
        ax.spines[s].set_linewidth(0.5)
    ax.tick_params(colors=INK_2, width=0.5)


def label_of(c):
    return c["name"].rsplit("-", 2)[0]  # drop the timestamp


def plot_curves(curves, out, logy=False):
    plt = _pyplot()
    if not plt:
        return
    fig, ax = plt.subplots(figsize=(8, 5), dpi=130)
    for i, c in enumerate(curves):
        pts = c["points"]
        if not pts:
            continue
        color = SERIES[i] if len(curves) <= len(SERIES) else INK_2
        ax.errorbar([p["rate"] for p in pts], [p["p99"] for p in pts], yerr=[p["p99_sd"] for p in pts],
                    fmt="-o", color=color, lw=2, ms=6, elinewidth=1, capsize=4,
                    label=label_of(c) if len(curves) > 1 else "p99 latency (mean ± std)")
        if c["max"]:
            m = c["max"]
            ax.annotate(f"max point {m['thr']:.0f} req/s", (m["rate"], m["p99"]), textcoords="offset points",
                        xytext=(-6, 10), ha="right", fontsize=9, color=INK)
    ax.axhline(SLO_MS, color=INK_2, ls="--", lw=1, label=f"SLO {SLO_MS:.0f} ms")
    if logy:
        ax.set_yscale("log")
    _style(ax, label_of(curves[0]) if len(curves) == 1 else "Load vs p99 latency",
           "Load (req/s offered)", "99th percentile latency (ms)")
    ax.legend(frameon=False, fontsize=9, labelcolor=INK)
    fig.tight_layout()
    fig.savefig(out)
    print(f"plot -> {out}")


def scaling(curves, out):
    rows = sorted(((len(c["nodes"]), c) for c in curves), key=lambda r: r[0])
    one = next((c for n, c in rows if n == 1 and c["max"]), None)
    lines = ["SCALING (max point per board count; ideal = boards x 1-board max point)",
             f"{'boards':>6}{'max thr':>10}{'load':>9}{'p99':>9}{'ideal':>9}{'efficiency':>12}   curve"]
    for n, c in rows:
        m = c["max"]
        ideal = n * one["max"]["thr"] if one else None
        eff = m["thr"] / ideal if m and ideal else None
        lines.append(f"{n:>6}{fmt(m and m['thr']):>10}{fmt(m and m['load']):>9}{fmt(m and m['p99']):>9}"
                     f"{fmt(ideal):>9}{fmt(eff, '.0%'):>12}   {c['name']}")
    print("\n".join(lines))
    plt = _pyplot()
    if not plt:
        return
    have = [(n, c["max"]["thr"]) for n, c in rows if c["max"]]
    if not have:
        return
    fig, ax = plt.subplots(figsize=(7, 4.5), dpi=130)
    ax.plot([n for n, _ in have], [t for _, t in have], "-o", color=SERIES[0], lw=2, ms=6, label="measured")
    if one:
        xs = [n for n, _ in rows]
        ax.plot(xs, [n * one["max"]["thr"] for n in xs], "--", color=INK_2, lw=1, label="ideal (linear)")
    _style(ax, "Max point throughput vs number of boards", "Boards", "Max point throughput (req/s)")
    ax.set_xticks(sorted({n for n, _ in rows}))
    ax.set_ylim(bottom=0)
    ax.legend(frameon=False, fontsize=9, labelcolor=INK)
    fig.tight_layout()
    fig.savefig(out)
    print(f"plot -> {out}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folders", nargs="+")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--overlay", action="store_true", help="all curves on one load-latency plot")
    mode.add_argument("--scaling", action="store_true", help="max point vs number of boards")
    mode.add_argument("--decide", action="store_true", help="<folder> <rate>: print median p99 and trial count")
    ap.add_argument("-o", "--out", help="output image for --overlay / --scaling")
    ap.add_argument("--logy", action="store_true", help="log-scale latency axis")
    a = ap.parse_args()

    if a.decide:
        folder, rate = a.folders[0], int(a.folders[1])
        c = load_curve(folder)
        p = next((p for p in c["points"] if p["rate"] == rate), None)
        stalls = c["stall_count"].get(rate, 0)
        print(f"{p['p99_median']:.3f} {p['trials']} {p['thr_median']:.3f} {stalls}" if p else f"nan 0 nan {stalls}")
        return
    curves = [load_curve(f) for f in a.folders]
    if a.scaling:
        scaling(curves, Path(a.out or "scaling.png"))
        return
    for c in curves:
        text = report(c)
        print(text + "\n")
        (c["dir"] / "curve.txt").write_text(text + "\n")
        write_csv(c)
        if not a.overlay:
            plot_curves([c], c["dir"] / "curve.png", a.logy)
    if a.overlay:
        plot_curves(curves, Path(a.out or "overlay.png"), a.logy)


if __name__ == "__main__":
    main()
