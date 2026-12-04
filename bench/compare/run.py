#!/usr/bin/env python3
"""Run the benchmarks in EasyC, Lua, Wren and Janet and compare their times.

    python3 bench/compare/run.py [--runs N] [--save FILE] [--lang LANG]... [NAME...]

Build the other interpreters first with bench/compare/build.py, and EasyC
with the linux-gcc-release preset. Each program's output is checked against
the `// output:` lines of the EasyC original (bench/NAME.ec), so every
language must compute the same result. Times are wall clock, best of --runs
runs, including process start-up. The ratio column is the language's time
divided by EasyC's: below 1 means faster than EasyC.
"""
import argparse
import json
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
BENCH = os.path.dirname(HERE)
ROOT = os.path.dirname(BENCH)
sys.path.insert(0, BENCH)
from run import expected_output  # noqa: E402  (bench/run.py)

OTHERS = os.path.join(ROOT, "build", "compare", "bin")
LANGS = {
    "easyc": (os.path.join(ROOT, "build", "linux-gcc-release", "bin", "easyc"), ["--no-color"],
              BENCH, ".ec"),
    "lua": (os.path.join(OTHERS, "lua"), [], os.path.join(HERE, "lua"), ".lua"),
    "wren": (os.path.join(OTHERS, "wren_run"), [], os.path.join(HERE, "wren"), ".wren"),
    "janet": (os.path.join(OTHERS, "janet"), [], os.path.join(HERE, "janet"), ".janet"),
}


def best_time(exe, opts, path, want, runs):
    """Best wall-clock time of `runs` runs, or an error message."""
    best = None
    for _ in range(runs):
        t0 = time.perf_counter()
        r = subprocess.run([exe, *opts, path], capture_output=True, text=True)
        dt = time.perf_counter() - t0
        if r.returncode != 0 or r.stdout != want:
            return None, f"exit {r.returncode}\n--- expected\n{want}--- got\n{r.stdout}{r.stderr}"
        best = dt if best is None else min(best, dt)
    return best, None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--save")
    ap.add_argument("--lang", action="append", choices=list(LANGS),
                    help="languages to run (repeatable; default: all)")
    ap.add_argument("names", nargs="*")
    args = ap.parse_args()

    langs = args.lang or list(LANGS)
    if "easyc" not in langs:
        langs.insert(0, "easyc")
    for lang in langs:
        if not os.path.exists(LANGS[lang][0]):
            hint = ("cmake --preset linux-gcc-release && cmake --build --preset linux-gcc-release"
                    if lang == "easyc" else "python3 bench/compare/build.py")
            sys.exit(f"no {lang} interpreter at {LANGS[lang][0]} (run: {hint})")
    names = args.names or sorted(f[:-3] for f in os.listdir(BENCH) if f.endswith(".ec"))

    times = {lang: {} for lang in langs}
    failed = False
    header = f"{'benchmark':<10}" + "".join(f" {lang:>8}" for lang in langs)
    header += "".join(f" {lang + '/ec':>9}" for lang in langs if lang != "easyc")
    print(header)
    for name in names:
        want = expected_output(os.path.join(BENCH, name + ".ec"))
        cells = []
        for lang in langs:
            exe, opts, d, ext = LANGS[lang]
            path = os.path.join(d, name + ext)
            if not os.path.exists(path):
                cells.append(f" {'-':>8}")
                continue
            t, err = best_time(exe, opts, path, want, args.runs)
            if err:
                print(f"{name} ({lang}) FAILED: {err}")
                failed = True
                cells.append(f" {'FAIL':>8}")
                continue
            times[lang][name] = round(t, 4)
            cells.append(f" {t:>7.3f}s")
        ec = times["easyc"].get(name)
        for lang in langs:
            if lang == "easyc":
                continue
            t = times[lang].get(name)
            cells.append(f" {t / ec:>8.2f}x" if t and ec else f" {'-':>9}")
        print(f"{name:<10}" + "".join(cells))

    # Geometric mean of each language's ratio to EasyC, over the benchmarks both ran.
    means = []
    for lang in langs:
        if lang == "easyc":
            continue
        common = [n for n in times[lang] if n in times["easyc"]]
        if not common:
            means.append(f" {'-':>9}")
            continue
        prod = 1.0
        for n in common:
            prod *= times[lang][n] / times["easyc"][n]
        means.append(f" {prod ** (1 / len(common)):>8.2f}x")
    print(f"{'geomean':<10}" + " " * (9 * len(langs)) + "".join(means))

    if args.save:
        with open(args.save, "w", encoding="utf-8") as f:
            json.dump({"runs": args.runs, "times": times}, f, indent=2)
            f.write("\n")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
