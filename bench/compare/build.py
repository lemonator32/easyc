#!/usr/bin/env python3
"""Download and build Lua, Wren and Janet for comparing them with EasyC.

    python3 bench/compare/build.py [--cc CC] [--out DIR]

Fetches pinned releases, checks each download against its SHA-256 below, and
compiles each interpreter with the same compiler and flags as EasyC's
linux-gcc-release preset (-O3 -DNDEBUG), so the comparison measures the
interpreters rather than build settings. Output goes to build/compare/
(bin/lua, bin/janet, bin/wren_run); nothing is installed or added to the
EasyC build.
"""
import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
FLAGS = ["-O3", "-DNDEBUG"]

# name -> list of (url, sha256, file name)
DOWNLOADS = {
    "lua": [
        ("https://www.lua.org/ftp/lua-5.4.9.tar.gz",
         "2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6", "lua-5.4.9.tar.gz"),
    ],
    "wren": [
        ("https://github.com/wren-lang/wren/archive/refs/tags/0.4.0.tar.gz",
         "23c0ddeb6c67a4ed9285bded49f7c91714922c2e7bb88f42428386bf1cf7b339", "wren-0.4.0.tar.gz"),
    ],
    # Janet's release ships the amalgamated source, so no bootstrap build is needed.
    "janet": [
        ("https://github.com/janet-lang/janet/releases/download/v1.43.1/janet.c",
         "3c463fbd642bc4c670167dd95625da32eec348fb564bb5f83be33a23cb49e9e2", "janet.c"),
        ("https://github.com/janet-lang/janet/releases/download/v1.43.1/janet.h",
         "406a4b7be7a517028a7ad6097f1271ccaf8c2d8f77e9be0dd169f8280ea68851", "janet.h"),
        ("https://github.com/janet-lang/janet/releases/download/v1.43.1/shell.c",
         "dbd05c7cc169c0e1bc031995d958ed1f6d0062b9bf6ae5b4c9b21b32fecff4c6", "shell.c"),
    ],
}

VERSIONS = {"lua": "Lua 5.4.9", "wren": "Wren 0.4.0", "janet": "Janet 1.43.1"}


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(dl_dir, url, digest, name):
    path = os.path.join(dl_dir, name)
    if not os.path.exists(path) or sha256(path) != digest:
        print(f"downloading {url}")
        tmp = path + ".part"
        with urllib.request.urlopen(url, timeout=120) as r, open(tmp, "wb") as f:
            shutil.copyfileobj(r, f)
        got = sha256(tmp)
        if got != digest:
            os.remove(tmp)
            sys.exit(f"{name}: SHA-256 mismatch (expected {digest}, got {got})")
        os.replace(tmp, path)
    return path


def extract(archive, dest):
    """Extract a tarball into dest and return its single top-level directory."""
    with tarfile.open(archive) as t:
        top = {m.name.split("/")[0] for m in t.getmembers()}
        if len(top) != 1:
            sys.exit(f"{archive}: expected one top-level directory")
        if hasattr(tarfile, "data_filter"):
            t.extractall(dest, filter="data")
        else:
            t.extractall(dest)
    return os.path.join(dest, top.pop())


def compile_exe(cc, out, sources, extra):
    cmd = [cc, *FLAGS, "-o", out, *sources, *extra]
    print(" ".join(os.path.relpath(c, ROOT) if os.path.isabs(c) else c for c in cmd[:4]), "...")
    subprocess.run(cmd, check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "compare"))
    args = ap.parse_args()

    dl_dir = os.path.join(args.out, "dl")
    src_dir = os.path.join(args.out, "src")
    bin_dir = os.path.join(args.out, "bin")
    for d in (dl_dir, src_dir, bin_dir):
        os.makedirs(d, exist_ok=True)

    files = {name: [fetch(dl_dir, *d) for d in ds] for name, ds in DOWNLOADS.items()}

    # Lua: every library file plus the stand-alone interpreter (lua.c), not luac.
    lua = os.path.join(extract(files["lua"][0], src_dir), "src")
    lua_src = [f for f in sorted(glob.glob(os.path.join(lua, "*.c"))) if not f.endswith("luac.c")]
    compile_exe(args.cc, os.path.join(bin_dir, "lua"), lua_src, ["-DLUA_USE_LINUX", "-lm", "-ldl"])

    # Wren: the VM and its optional modules, run by our small host (Wren's own
    # command-line tool is a separate project built on libuv).
    wren = os.path.join(extract(files["wren"][0], src_dir), "src")
    wren_src = sorted(glob.glob(os.path.join(wren, "vm", "*.c")) +
                      glob.glob(os.path.join(wren, "optional", "*.c")))
    compile_exe(args.cc, os.path.join(bin_dir, "wren_run"),
                wren_src + [os.path.join(HERE, "wren_run.c")],
                ["-I" + os.path.join(wren, d) for d in ("include", "vm", "optional")] + ["-lm"])

    # Janet: the amalgamation and its stand-alone shell.
    janet_c, _, shell_c = files["janet"]
    compile_exe(args.cc, os.path.join(bin_dir, "janet"), [janet_c, shell_c],
                ["-I" + dl_dir, "-lm", "-lpthread", "-ldl", "-lrt"])

    # The embedding comparison hosts (embed/): each library compiled into its host.
    embed = os.path.join(HERE, "embed")
    lua_lib = [f for f in lua_src if not f.endswith("lua.c")]
    compile_exe(args.cc, os.path.join(bin_dir, "lua_host"), lua_lib + [os.path.join(embed, "lua_host.c")],
                ["-I" + lua, "-DLUA_USE_LINUX", "-lm", "-ldl"])
    compile_exe(args.cc, os.path.join(bin_dir, "wren_host"),
                wren_src + [os.path.join(embed, "wren_host.c")],
                ["-I" + os.path.join(wren, d) for d in ("include", "vm", "optional")] + ["-lm"])
    compile_exe(args.cc, os.path.join(bin_dir, "janet_host"), [janet_c, os.path.join(embed, "janet_host.c")],
                ["-I" + dl_dir, "-lm", "-lpthread", "-ldl", "-lrt"])
    easyc_lib = os.path.join(ROOT, "build", "linux-gcc-release", "lib", "libeasyc.a")
    if os.path.exists(easyc_lib):
        compile_exe(args.cc, os.path.join(bin_dir, "easyc_host"), [os.path.join(embed, "easyc_host.c")],
                    ["-I" + os.path.join(ROOT, "include"), "-DEC_STATIC", easyc_lib, "-lm"])
    else:
        print("skipped easyc_host: build the linux-gcc-release preset first")

    with open(os.path.join(args.out, "versions.txt"), "w", encoding="utf-8") as f:
        cc_version = subprocess.run([args.cc, "--version"], capture_output=True, text=True).stdout
        f.write(f"compiler: {cc_version.splitlines()[0]}\nflags: {' '.join(FLAGS)}\n")
        for name, v in VERSIONS.items():
            f.write(f"{name}: {v}\n")
    print(f"built {', '.join(VERSIONS.values())} in {os.path.relpath(bin_dir, ROOT)}")


if __name__ == "__main__":
    main()
