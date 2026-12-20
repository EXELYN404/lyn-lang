#!/usr/bin/env python3
"""Compiler + output size benchmark (Lyn vs the Rust toolchain when present)."""
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))

PROG = """
import std.io
import std.json
struct Agent { name: str  tokens: int = 0  invariant tokens >= 0 }
fn score(a: Agent, weight: int) -> int
    requires weight > 0
    ensures result >= 0
{
    return a.tokens * weight
}
fn main() -> int {
    let mut total = 0
    let agents = [Agent { name: "a", tokens: 10 }, Agent { name: "b", tokens: 20 }]
    for a in agents { total = total + score(a, 3) }
    let o = json.object()
    json.set_int(o, "total", total)
    io.println(json.encode(o))
    return 0
}
"""

RUST = """
fn score(tokens: i64, weight: i64) -> i64 { tokens * weight }
fn main() {
    let agents = [("a", 10i64), ("b", 20i64)];
    let mut total = 0i64;
    for (_, t) in agents { total += score(t, 3); }
    println!("{{\\"total\\":{}}}", total);
}
"""


def time_build(cmd, runs=3):
    best = 1e9
    for _ in range(runs):
        t0 = time.perf_counter()
        r = subprocess.run(cmd, capture_output=True)
        dt = time.perf_counter() - t0
        if r.returncode != 0:
            return None, r.stderr.decode()[:300]
        best = min(best, dt)
    return best, None


def main():
    tmp = tempfile.mkdtemp(prefix="lynbench")
    src = os.path.join(tmp, "bench.lyn")
    with open(src, "w") as fh:
        fh.write(PROG)
    out = os.path.join(tmp, "bench")
    t, err = time_build([LYN, "build", src, "-o", out, "--release"])
    print("lyn compiler      : %6.1f KB" % (os.path.getsize(LYN) / 1024))
    if t is None:
        print("lyn build failed:", err)
        return 1
    print("lyn build (3x min): %6.0f ms" % (t * 1000))
    print("lyn output binary : %6.1f KB" % (os.path.getsize(out) / 1024))
    r = subprocess.run([out], capture_output=True, text=True)
    print("lyn output        :", r.stdout.strip())

    if shutil.which("rustc"):
        rsrc = os.path.join(tmp, "bench.rs")
        with open(rsrc, "w") as fh:
            fh.write(RUST)
        rout = os.path.join(tmp, "benchrs")
        t2, err2 = time_build(["rustc", "-O", rsrc, "-o", rout], runs=1)
        if t2:
            print("rustc -O          : %6.0f ms" % (t2 * 1000))
            print("rust output binary: %6.1f KB" % (os.path.getsize(rout) / 1024))
    else:
        print("rustc             : not present on PATH (comparison skipped)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
