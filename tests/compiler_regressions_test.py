#!/usr/bin/env python3
"""Compiler regressions that need to inspect generated C, not only stdout."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))


def main():
    with tempfile.TemporaryDirectory(prefix="lyn-compiler-regression-") as tmp:
        binary = os.path.join(tmp, "nested")
        env = dict(os.environ, LYN_KEEP_C="1")
        result = subprocess.run(
            [LYN, "build", os.path.join(ROOT, "tests/lang/43_nested_loops.lyn"),
             "-o", binary, "--release"],
            capture_output=True, text=True, env=env, timeout=60)
        if result.returncode != 0:
            print(result.stderr)
            return 1
        marker = "generated C kept at "
        cpath = next((line.split(marker, 1)[1].strip()
                      for line in result.stderr.splitlines() if marker in line), None)
        if not cpath or not os.path.isfile(cpath):
            print("FAIL: compiler did not keep generated C")
            return 1
        with open(cpath, encoding="utf-8") as f:
            generated = f.read()
        if "_lyn_idx_8" not in generated:
            print("FAIL: nested list loop did not use the collision-safe counter")
            return 1
        if "__k8" in generated:
            print("FAIL: generated C still contains the reserved __k8 identifier")
            return 1
        run = subprocess.run([binary], capture_output=True, text=True, timeout=30)
        if run.returncode != 0 or run.stdout.strip() != "256":
            print("FAIL: nested list loop output: %r" % run.stdout)
            return 1
        # Formatter round-trip: inferred lambda types must survive `lyn fmt`.
        fmt_src = os.path.join(tmp, "lambda_fmt.lyn")
        with open(fmt_src, "w", encoding="utf-8") as f:
            f.write("""import std.io

fn main() -> int {
    let base: int = 10
    let add = |x: int| { return x + base }
    let mul = |x: int| { x * 2 }
    io.println(add(3) + mul(1))
    return 0
}
""")
        fmt = subprocess.run([LYN, "fmt", fmt_src], capture_output=True,
                             text=True, timeout=30)
        if fmt.returncode != 0:
            print("FAIL: lyn fmt rejected a block lambda:", fmt.stderr)
            return 1
        fmt_bin = os.path.join(tmp, "lambda_fmt")
        build = subprocess.run([LYN, "build", fmt_src, "-o", fmt_bin,
                                "--release"], capture_output=True, text=True,
                               timeout=60)
        if build.returncode != 0:
            print("FAIL: formatted lambda did not build:", build.stderr)
            return 1
        run = subprocess.run([fmt_bin], capture_output=True, text=True,
                             timeout=30)
        if run.returncode != 0 or run.stdout.strip() != "15":
            print("FAIL: formatted lambda output: %r" % run.stdout)
            return 1
        # A bare call to a void function must execute, not be dropped.
        void_src = os.path.join(tmp, "void_call.lyn")
        with open(void_src, "w", encoding="utf-8") as f:
            f.write("""import std.io

fn touch(x: int) {
    io.println("void {x}")
}

fn main() -> int {
    touch(7)
    return 0
}
""")
        void_bin = os.path.join(tmp, "void_call")
        build = subprocess.run([LYN, "build", void_src, "-o", void_bin,
                                "--release"], capture_output=True, text=True,
                               timeout=60)
        if build.returncode != 0:
            print("FAIL: void-call program did not build:", build.stderr)
            return 1
        run = subprocess.run([void_bin], capture_output=True, text=True,
                             timeout=30)
        if run.returncode != 0 or run.stdout.strip() != "void 7":
            print("FAIL: void-call output: %r" % run.stdout)
            return 1
    print("compiler regression ok: list loops, lambda fmt, and void calls")
    return 0


if __name__ == "__main__":
    sys.exit(main())
