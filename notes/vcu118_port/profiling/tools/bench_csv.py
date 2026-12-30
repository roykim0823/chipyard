#!/usr/bin/env python3
"""Collect the CSV lines of the profiling drivers from run logs.

Logs are whatever was captured from the board: `uart_tsi.py ... | tee`
for bare-metal, a picocom --logfile (or redirected stdout) for Linux.  Only
lines with the drivers' prefixes are used; the loader's own output, progress
bars (\\r) and console noise are ignored.

Writes to OUTDIR:
  <bench>.csv           one row per run: driver columns, `log`, and one
                        `ev_<EVENT>` column per event in any legend (filled
                        from the run's group, empty otherwise)
  <bench>_counters.csv  long form: one row per (run, counter), with event names
                        from the CSVG legend (group 0 runs have no counters)

A group may list one event twice (a self-check); both slots must agree.

Usage:
  bench_csv.py -o results/e0 logs/e0_*.log
"""
import argparse
import csv
import os
import sys

PREFIXES = ("CSVI,", "CSVG,", "CSVH,", "CSV,", "CSVS,")


def lines_of(path):
    with open(path, "rb") as f:
        text = f.read().decode("latin1")
    for raw in text.split("\n"):
        # A progress bar rewrites its line with \r; keep each segment.
        for seg in raw.split("\r"):
            seg = seg.strip()
            if seg.startswith(PREFIXES):
                yield seg
            elif seg.startswith("exit code"):
                yield "EXIT," + seg.split()[-1]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("logs", nargs="+", help="log files")
    ap.add_argument("-o", "--outdir", required=True, help="output directory")
    a = ap.parse_args()

    headers = {}   # bench -> column list (without the CSV/bench prefix)
    legend = {}    # group -> [8 event names]
    rows = {}      # bench -> list of dict
    problems = []

    for path in a.logs:
        log = os.path.basename(path)
        seen_summary = set()
        seen_rows = set()
        exit_codes = []
        for line in lines_of(path):
            f = line.split(",")
            kind = f[0]
            if kind == "CSVG":
                g, names = int(f[1]), f[2:]
                if len(names) != 8:
                    problems.append(f"{log}: bad legend line: {line}")
                elif g in legend and legend[g] != names:
                    problems.append(f"{log}: legend for group {g} differs from an earlier log")
                else:
                    legend[g] = names
            elif kind == "CSVH":
                bench, cols = f[1], f[2:]
                if bench in headers and headers[bench] != cols:
                    problems.append(f"{log}: header for {bench} differs from an earlier log")
                headers[bench] = cols
            elif kind == "CSV":
                bench = f[1]
                if bench not in headers:
                    problems.append(f"{log}: row before header for {bench}")
                    continue
                vals = f[2:]
                if len(vals) != len(headers[bench]):
                    problems.append(f"{log}: {bench} row has {len(vals)} fields, header {len(headers[bench])}: {line[:80]}")
                    continue
                r = dict(zip(headers[bench], vals))
                r["log"] = log
                rows.setdefault(bench, []).append(r)
                seen_rows.add(bench)
            elif kind == "CSVS":
                seen_summary.add(f[1])
                fields = dict(kv.split("=", 1) for kv in f[4:] if "=" in kv)
                print(f"  {log}: {f[1]} table={f[2]} env={f[3]} "
                      f"rows={fields.get('rows')} pass={fields.get('pass')} "
                      f"fail={fields.get('fail')} skip={fields.get('skip')}")
                if fields.get("fail", "0") != "0":
                    problems.append(f"{log}: {f[1]} reports fail={fields['fail']}")
            elif kind == "EXIT":
                exit_codes.append(f[1])
        for bench in seen_rows - seen_summary:
            problems.append(f"{log}: no CSVS summary for {bench} (truncated log or crash)")
        if exit_codes and exit_codes[-1] != "0":
            problems.append(f"{log}: loader reported exit code {exit_codes[-1]}")

    # Name the counter values of each run.
    ev_names = []
    for g in sorted(legend):
        for n in legend[g]:
            if n != "-" and n not in ev_names:
                ev_names.append(n)
    for bench, rs in rows.items():
        for r in rs:
            for n in ev_names:
                r["ev_" + n] = ""
            g = int(r["group"])
            if g <= 0 or int(r["pass"]) == -2 or g not in legend:
                continue
            for k, n in enumerate(legend[g]):
                v = r[f"c{k}"]
                if r["ev_" + n] not in ("", v):
                    problems.append(f"{r['log']}: {bench} idx {r['idx']} rep {r['rep']}: "
                                    f"{n} read twice in group {g} with different values "
                                    f"({r['ev_' + n]} vs {v})")
                r["ev_" + n] = v

    os.makedirs(a.outdir, exist_ok=True)
    for bench, rs in rows.items():
        cols = headers[bench] + ["log"] + ["ev_" + n for n in ev_names]
        out = os.path.join(a.outdir, f"{bench}.csv")
        with open(out, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=cols)
            w.writeheader()
            w.writerows(rs)
        n_long = 0
        out_long = os.path.join(a.outdir, f"{bench}_counters.csv")
        keys = [c for c in headers[bench] if c not in ("group", "rep", "pass", "cycles", "instret")
                and not (c.startswith("c") and c[1:].isdigit())]
        with open(out_long, "w", newline="") as f:
            w = csv.writer(f)
            w.writerow(keys + ["group", "rep", "pass", "cycles", "event", "value", "log"])
            for r in rs:
                g = int(r["group"])
                if g <= 0 or int(r["pass"]) == -2:
                    continue
                names = legend.get(g)
                if not names:
                    problems.append(f"{r['log']}: no legend for group {g}")
                    continue
                for k in range(8):
                    w.writerow([r[c] for c in keys] + [g, r["rep"], r["pass"], r["cycles"],
                                                       names[k], r[f"c{k}"], r["log"]])
                    n_long += 1
        print(f"  wrote {out} ({len(rs)} runs), {out_long} ({n_long} counter values)")

    if problems:
        sys.stdout.flush()
        print("\nPROBLEMS:", file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
