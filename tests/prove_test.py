#!/usr/bin/env python3
"""Z3 proof pass: proven postcondition, counterexample, and JSON output."""
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))


def run(src):
    with tempfile.NamedTemporaryFile("w", suffix=".lyn", delete=False) as fh:
        fh.write(src)
        path = fh.name
    try:
        return subprocess.run([LYN, "verify", path, "--prove", "--ai-json"],
                              capture_output=True, text=True)
    finally:
        os.unlink(path)


def main():
    if subprocess.run(["sh", "-c", "command -v z3"], capture_output=True).returncode != 0:
        print("prove test: skipped (z3 not installed)")
        return 0

    good = run("fn inc(x: int) -> int\n    ensures result == old(x) + 1\n{\n"
               "    return x + 1\n}\nfn main() -> int { return inc(1) }\n")
    assert good.returncode == 0, good.stdout + good.stderr
    doc = json.loads(good.stdout.strip().splitlines()[-1])
    assert doc["ok"] and doc["z3"], doc

    bad = run("fn bad(x: int) -> int\n    ensures result > old(x)\n{\n"
              "    return x\n}\nfn main() -> int { return bad(1) }\n")
    assert bad.returncode != 0, bad.stdout + bad.stderr
    doc = json.loads(bad.stdout.strip().splitlines()[-1])
    assert not doc["ok"] and doc["counterexamples"], doc
    print("prove test: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
