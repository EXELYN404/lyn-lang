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
    print("compiler regression ok: collision-safe list loop counter")
    return 0


if __name__ == "__main__":
    sys.exit(main())
