#!/usr/bin/env python3
"""Round 2b: inline test blocks, fuzz inputs, and failure exit status."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))

PASSING = r'''
fn clamp(x: int, lo: int, hi: int) -> int
    requires lo >= 0
    requires hi >= lo
    ensures result >= lo
    ensures result <= hi
{
    if x < lo { return lo }
    if x > hi { return hi }
    return x
}

test "clamp" {
    assert_eq(clamp(5, 1, 3), 3)
}
'''

FAILING = r'''
test "must fail" {
    assert_eq(1, 2)
}
'''


def run(args):
    return subprocess.run([LYN] + args, capture_output=True, text=True,
                          errors="replace", timeout=120)


def main():
    with tempfile.TemporaryDirectory(prefix="lyn-tests-") as tmp:
        good = os.path.join(tmp, "good.lyn")
        bad = os.path.join(tmp, "bad.lyn")
        with open(good, "w", encoding="utf-8") as fh:
            fh.write(PASSING)
        with open(bad, "w", encoding="utf-8") as fh:
            fh.write(FAILING)

        p = run(["test", good, "--fuzz", "50"])
        print(p.stdout, end="")
        if p.returncode != 0 or "ok   clamp" not in p.stdout or "fuzz clamp" not in p.stdout:
            print("inline/fuzz test did not pass")
            return 1

        p = run(["test", bad])
        print(p.stdout, end="")
        if p.returncode == 0 or "FAIL must fail" not in p.stdout:
            print("failing test block did not fail the run")
            return 1

        p = run(["test", good, "--fuzz", "10", "--asan"])
        if p.returncode != 0:
            print(p.stdout)
            print(p.stderr)
            print("test blocks are not ASan-clean")
            return 1
        print("test blocks, fuzz constraints, failure status, and ASan: ok")
        return 0


if __name__ == "__main__":
    sys.exit(main())
