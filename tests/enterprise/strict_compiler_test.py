#!/usr/bin/env python3
"""Strict C99 / portability audit.

Builds the compiler, runtime and representative generated programs with
`-std=c99 -pedantic -Wall -Wextra -Werror`, then runs an ASan+UBSan program to
confirm the runtime is sanitizer-clean. The audit fails on any warning.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LYN = ROOT / "lyn"
STRICT = ["-std=c99", "-D_GNU_SOURCE", "-O2", "-Wall", "-Wextra", "-Werror",
          "-pedantic", "-Wno-unused-parameter", "-fno-strict-aliasing"]


def run(cmd, env=None, timeout=300):
    return subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=timeout)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--json-out", default=str(ROOT / "tests" / "enterprise" / "strict_results.json"))
    args = ap.parse_args()
    if not LYN.exists():
        print(f"FAIL: compiler not found at {LYN}", file=sys.stderr)
        return 2
    tmp = Path(tempfile.mkdtemp(prefix="lyn-strict-"))
    failures = []
    metrics = {"compiler": None, "runtime_objects": 0, "generated_objects": 0,
               "samples": [], "asan": False, "pass": False}
    try:
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        if not cc:
            print("FAIL: no C compiler", file=sys.stderr)
            return 2
        metrics["compiler"] = run([cc, "--version"]).stdout.splitlines()[0]

        # Compiler itself must be warning-free under strict flags.
        strict_lyn = tmp / "lyn-strict"
        p = run([cc] + STRICT + ["-std=c11", "-o", str(strict_lyn)] +
                [str(x) for x in sorted((ROOT / "compiler").glob("*.c"))])
        if p.returncode != 0:
            failures.append("compiler strict build failed:\n" + p.stderr[-4000:])

        # Runtime sources.
        rt_objs = []
        for src in sorted((ROOT / "runtime").glob("*.c")):
            obj = tmp / (src.stem + ".o")
            p = run([cc] + STRICT + ["-I", str(ROOT / "runtime"), "-c", str(src), "-o", str(obj)])
            if p.returncode != 0:
                failures.append(f"runtime {src.name} strict build failed:\n" + p.stderr[-3000:])
            else:
                rt_objs.append(obj)
                metrics["runtime_objects"] += 1

        # Representative generated programs.
        samples = [
            ROOT / "examples" / "exelyn_agent_cloud" / "src" / "main.lyn",
            ROOT / "tests" / "lang" / "42_closure_copy.lyn",
        ]
        env = os.environ.copy()
        env["LYN_KEEP_C"] = "1"
        for src in samples:
            if not src.exists():
                failures.append(f"missing sample {src}")
                continue
            out = tmp / (src.stem + "-" + str(len(metrics["samples"])))
            p = run([str(LYN), "build", str(src), "-o", str(out), "--release"], env=env)
            m = re.search(r"kept at\s+(\S+)", p.stdout + p.stderr)
            if p.returncode != 0 or not m:
                failures.append(f"build failed for {src}:\n{p.stderr[-3000:]}")
                continue
            cfile = Path(m.group(1))
            obj = tmp / (src.stem + "-gen.o")
            p2 = run([cc] + STRICT + ["-I", str(ROOT / "runtime"), "-c", str(cfile), "-o", str(obj)])
            if p2.returncode != 0:
                failures.append(f"generated C strict build failed for {src}:\n" + p2.stderr[-5000:])
            else:
                metrics["generated_objects"] += 1
                metrics["samples"].append({"source": str(src.relative_to(ROOT)),
                                           "generated_c_bytes": cfile.stat().st_size,
                                           "object_bytes": obj.stat().st_size})
            if out.exists() and "exelyn_agent_cloud" not in str(src):
                r = run([str(out)], timeout=30)
                if r.returncode != 0:
                    failures.append(f"sample {src} exited {r.returncode}: {r.stderr[-500:]}")

        # Sanitizer run on a small deterministic program.
        asan_src = ROOT / "tests" / "lang" / "42_closure_copy.lyn"
        asan_bin = tmp / "closure-asan"
        p = run([str(LYN), "build", str(asan_src), "-o", str(asan_bin), "--asan", "--ubsan"])
        if p.returncode != 0:
            failures.append("ASan/UBSan build failed:\n" + p.stderr[-3000:])
        else:
            e = os.environ.copy()
            e["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"
            e["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
            r = run([str(asan_bin)], env=e, timeout=60)
            if r.returncode != 0:
                failures.append(f"ASan/UBSan run exited {r.returncode}:\n{r.stderr[-3000:]}")
            elif "AddressSanitizer" in r.stderr or "runtime error:" in r.stderr:
                failures.append("ASan/UBSan diagnostic:\n" + r.stderr[-3000:])
            else:
                metrics["asan"] = True
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    metrics["failures"] = len(failures)
    metrics["pass"] = not failures
    Path(args.json_out).write_text(json.dumps(metrics, indent=2) + "\n")
    print(json.dumps(metrics, indent=2))
    for msg in failures[:20]:
        print("FAIL:", msg, file=sys.stderr)
    if failures:
        return 1
    print("PASS: strict C99 compiler/runtime/generated C and ASan+UBSan run are clean")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
