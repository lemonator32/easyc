#!/usr/bin/env python3
"""Run the embedding comparison hosts and report their size and call costs.

    python3 bench/compare/embed/run.py [--runs N]

Build the hosts first with bench/compare/build.py (after building EasyC with
the linux-gcc-release preset). Each host does the same task (see
easyc_host.c): register two native functions, load a script, call a script
function once successfully and once so that it fails, then time a million
calls from C into the script and a million from the script into C.

For each host this reports:
  lines   non-blank, non-comment lines of the host's C file (common.h, shared
          by all hosts, is not counted)
  api     distinct library functions and macros the host uses
  setup   creating the interpreter, registering natives and loading the
          script, in microseconds
  C->s    nanoseconds per call from C into a script function
  s->C    nanoseconds per call from a script into a native function
The times are the best of --runs runs.
"""
import argparse
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
BIN = os.path.join(ROOT, "build", "compare", "bin")

# language -> (script extension, regex of the library's API identifiers)
HOSTS = {
    "easyc": ("ec", r"\bec_[a-z_]+(?=\s*\()"),
    "lua": ("lua", r"\b(?:lua|luaL)_[A-Za-z_]+(?=\s*\()"),
    "wren": ("wren", r"\bwren[A-Z][A-Za-z]*(?=\s*\()"),
    "janet": ("janet", r"\bjanet_[a-z_]+(?=\s*\()"),
}

EXPECTED = re.compile(
    r"\[script\] scoring Ada\nscore: 370\n\[script\] scoring Bob\n"
    r"error: (?:\S+: )?seconds must be positive\ncalls: 1000000 1000000\n$")


def code_lines(path):
    """Non-blank lines outside comments (C comments: // and /* */)."""
    text = open(path, encoding="utf-8").read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//[^\n]*", "", text)
    return sum(1 for line in text.splitlines() if line.strip())


def api_names(path, pattern):
    text = open(path, encoding="utf-8").read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return sorted(set(re.findall(pattern, text)))


def run_host(lang, ext):
    exe = os.path.join(BIN, f"{lang}_host")
    script = os.path.join(HERE, f"script.{ext}")
    r = subprocess.run([exe, script], capture_output=True, text=True)
    if r.returncode != 0 or not EXPECTED.match(r.stdout):
        sys.exit(f"{lang}_host failed (exit {r.returncode}):\n{r.stdout}{r.stderr}")
    return {k: float(v) for k, v in (line.split() for line in r.stderr.splitlines())}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--runs", type=int, default=5)
    ap.add_argument("--list-api", action="store_true", help="print the API names each host uses")
    args = ap.parse_args()

    for lang in HOSTS:
        if not os.path.exists(os.path.join(BIN, f"{lang}_host")):
            sys.exit(f"no {lang}_host in {BIN} (run: python3 bench/compare/build.py)")

    print(f"{'host':<7} {'lines':>5} {'api':>4} {'setup':>9} {'C->s':>8} {'s->C':>8}")
    for lang, (ext, pattern) in HOSTS.items():
        src = os.path.join(HERE, f"{lang}_host.c")
        names = api_names(src, pattern)
        best = {}
        for _ in range(args.runs):
            for k, v in run_host(lang, ext).items():
                best[k] = min(best.get(k, v), v)
        print(f"{lang:<7} {code_lines(src):>5} {len(names):>4} {best['setup_us']:>7.0f}us "
              f"{best['c_to_script_ns']:>6.1f}ns {best['script_to_c_ns']:>6.1f}ns")
        if args.list_api:
            print("        " + " ".join(names))


if __name__ == "__main__":
    main()
