#!/usr/bin/env python3
"""Round 2: build every run-mode test with AddressSanitizer and require zero
leaks and zero memory errors."""
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
sys.path.insert(0, os.path.join(ROOT, "tests"))
from run_tests import (parse_header, TESTDIR, SUPPORT,  # noqa: E402
                       verify_directory_regression, release_features_regression)


def main():
    work = os.path.join(ROOT, ".build", "asan")
    os.makedirs(work, exist_ok=True)
    if os.path.isdir(SUPPORT):
        for support in os.listdir(SUPPORT):
            if support.endswith(".lyn"):
                shutil.copy2(os.path.join(SUPPORT, support), os.path.join(work, support))
    files = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".lyn"))
    passed = failed = 0
    for f in files:
        meta, src = parse_header(os.path.join(TESTDIR, f))
        if meta["mode"] != "run":
            continue
        prog = os.path.join(work, f)
        with open(prog, "w", encoding="utf-8") as fh:
            fh.write(src)
        binary = os.path.join(work, f[:-4])
        build = subprocess.run([LYN, "build", prog, "-o", binary, "--asan"],
                               capture_output=True, text=True)
        if build.returncode != 0:
            failed += 1
            print("FAIL %s (build)" % f)
            print(build.stderr[:600])
            continue
        # contract violations abort on purpose; live objects at exit() are not
        # leaks, so leak detection is disabled for those cases
        opts = "detect_leaks=0" if meta["exit"] == 3 else "detect_leaks=1"
        run = subprocess.run([binary], capture_output=True, text=True,
                             env=dict(os.environ, ASAN_OPTIONS=opts))
        bad = []
        if meta["exit"] != 3 and ("LeakSanitizer" in run.stderr or
                                  "AddressSanitizer" in run.stderr):
            bad.append("sanitizer report")
        if run.returncode != meta["exit"]:
            bad.append("exit %d != %d" % (run.returncode, meta["exit"]))
        if bad:
            failed += 1
            print("FAIL %s: %s" % (f, ", ".join(bad)))
            print(run.stderr[:900])
        else:
            passed += 1
            print("ok   %s" % f)
    directory_problems = verify_directory_regression()
    if directory_problems:
        failed += 1
        print("FAIL directory verification")
        for problem in directory_problems:
            print("     - %s" % problem)
    else:
        passed += 1
        print("ok   directory verification")
    feature_problems = release_features_regression()
    if feature_problems:
        failed += 1
        print("FAIL release features")
        for problem in feature_problems:
            print("     - %s" % problem)
    else:
        passed += 1
        print("ok   release features")
    print("\nASAN: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
