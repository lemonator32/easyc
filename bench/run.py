#!/usr/bin/env python3
"""Run the EasyC benchmarks (bench/*.ec) and report their times.

    python3 bench/run.py [--easyc PATH] [--runs N] [--save FILE] [--compare FILE] [NAME...]

Each benchmark's output is checked against the `// output:` lines in its
file, so a faster interpreter that computes something else fails loudly.
The time is the best of --runs runs (wall clock). --save writes the times as
JSON; --compare prints the speedup against such a file.

Use an optimized build: cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release
"""
import argparse
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def expected_output(path):
    lines = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            if line.startswith("// output: "):
                lines.append(line[len("// output: "):].rstrip("\n"))
    return "".join(l + "\n" for l in lines)


def run_once(easyc, path):
    t0 = time.perf_counter()
    r = subprocess.run([easyc, "--no-color", path], capture_output=True, text=True)
    dt = time.perf_counter() - t0
    return dt, r


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--easyc", default=os.path.join(ROOT, "build", "linux-gcc-release", "bin", "easyc"))
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--save")
    ap.add_argument("--compare")
    ap.add_argument("names", nargs="*")
    args = ap.parse_args()

    if not os.path.exists(args.easyc):
        sys.exit(f"no easyc at {args.easyc} (build the linux-gcc-release preset or pass --easyc)")
    names = args.names or sorted(f[:-3] for f in os.listdir(HERE) if f.endswith(".ec"))
    baseline = {}
    if args.compare:
        with open(args.compare, encoding="utf-8") as f:
            baseline = json.load(f)["times"]

    times = {}
    failed = False
    print(f"{'benchmark':<10} {'time':>8}" + (f" {'before':>8} {'speedup':>8}" if baseline else ""))
    for name in names:
        path = os.path.join(HERE, name + ".ec")
        want = expected_output(path)
        best = None
        for _ in range(args.runs):
            dt, r = run_once(args.easyc, path)
            if r.returncode != 0 or r.stdout != want:
                print(f"{name:<10} FAILED (exit {r.returncode})\n--- expected\n{want}--- got\n{r.stdout}{r.stderr}")
                failed = True
                best = None
                break
            best = dt if best is None else min(best, dt)
        if best is None:
            continue
        times[name] = round(best, 4)
        line = f"{name:<10} {best:>7.3f}s"
        if name in baseline:
            line += f" {baseline[name]:>7.3f}s {baseline[name] / best:>7.2f}x"
        print(line)

    if baseline and times:
        common = [n for n in times if n in baseline]
        if common:
            prod = 1.0
            for n in common:
                prod *= baseline[n] / times[n]
            print(f"{'geomean':<10} {'':>8} {'':>8} {prod ** (1 / len(common)):>7.2f}x")
    if args.save:
        with open(args.save, "w", encoding="utf-8") as f:
            json.dump({"easyc": args.easyc, "runs": args.runs, "times": times}, f, indent=2)
            f.write("\n")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
