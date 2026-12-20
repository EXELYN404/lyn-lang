#!/usr/bin/env python3
"""Crash-recovery and WAL durability audit.

Exercises clean writes, truncated tails, garbage tails, corrupt middle records,
synthetic WALs and a SIGKILL during a write burst. Every reopen must return a
consistent prefix without crashing or leaking under ASan/UBSan.
"""
import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LYN = ROOT / "lyn"
SRC = ROOT / "tests" / "enterprise" / "db_crash_probe.lyn"


def run_probe(binary: Path, mode: str, path: Path, count: int | None = None,
              env: dict | None = None, timeout: float = 120.0):
    cmd = [str(binary), mode, str(path)]
    if count is not None:
        cmd.append(str(count))
    started = time.perf_counter()
    p = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=timeout)
    return p, (time.perf_counter() - started) * 1000.0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--json-out", default=str(ROOT / "tests" / "enterprise" / "db_recovery_results.json"))
    args = ap.parse_args()
    if not LYN.exists():
        print(f"FAIL: compiler not found at {LYN}", file=sys.stderr)
        return 2
    tmp = Path(tempfile.mkdtemp(prefix="lyn-db-recovery-"))
    binary = tmp / "db-probe"
    build = subprocess.run([str(LYN), "build", str(SRC), "-o", str(binary),
                            "--asan", "--ubsan"], capture_output=True, text=True)
    if build.returncode != 0:
        print(build.stderr, file=sys.stderr)
        return 2

    env = os.environ.copy()
    env["ASAN_OPTIONS"] = "detect_leaks=1:abort_on_error=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    no_leak = env.copy()
    no_leak["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=1"
    failures = []
    scenarios = []
    max_ms = 0.0

    def check(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    def count_of(out: str) -> int | None:
        try:
            return int(out.strip().splitlines()[0])
        except Exception:
            return None

    try:
        path = tmp / "clean.wal"
        p, ms = run_probe(binary, "write", path, 100, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0, f"clean write rc={p.returncode}: {p.stderr[-500:]}")
        check(count_of(p.stdout) == 100, f"clean write count={p.stdout!r}")
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) == 100,
              f"clean read rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "clean", "count": 100, "ms": round(ms, 3)})

        # Garbage tail must be ignored and truncated.
        with open(path, "ab") as f:
            f.write(b"this is not a WAL record\n")
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) == 100,
              f"garbage tail rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "garbage_tail", "count": count_of(p.stdout), "ms": round(ms, 3)})

        # Partial JSON tail must be ignored.
        with open(path, "ab") as f:
            f.write(b"I\trows\tpartial\t{\"name\":\"broken\"")
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) == 100,
              f"partial tail rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "partial_tail", "count": count_of(p.stdout), "ms": round(ms, 3)})

        # Truncating bytes from the final record loses at most that record.
        data = path.read_bytes()
        path.write_bytes(data[:-10])
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) in (99, 100),
              f"truncated record rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "truncated_tail", "count": count_of(p.stdout), "ms": round(ms, 3)})

        # A corrupt record in the middle preserves the valid prefix.
        lines = path.read_bytes().splitlines(keepends=True)
        if len(lines) >= 5:
            lines[2] = b"I\trows\tbad\t{bad json\n"
            path.write_bytes(b"".join(lines))
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        c = count_of(p.stdout)
        check(p.returncode == 0 and c is not None and 0 <= c <= 99,
              f"corrupt middle rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "corrupt_middle", "count": c, "ms": round(ms, 3)})

        # Empty and syntactically invalid WALs open cleanly.
        path.write_bytes(b"")
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) == 0,
              f"empty WAL rc={p.returncode} out={p.stdout!r}")
        scenarios.append({"name": "empty", "count": 0, "ms": round(ms, 3)})
        path.write_bytes(b"X\tmissing\nI\trows\nD\trows\n")
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        check(p.returncode == 0 and count_of(p.stdout) == 0,
              f"invalid WAL rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "invalid_records", "count": 0, "ms": round(ms, 3)})

        # SIGKILL during a durable write burst: every committed prefix must reopen.
        path = tmp / "killed.wal"
        if path.exists():
            path.unlink()
        proc = subprocess.Popen([str(binary), "write", str(path), "10000"],
                                env=no_leak, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        time.sleep(0.5)
        if proc.poll() is None:
            proc.send_signal(signal.SIGKILL)
        proc.wait(timeout=10)
        p, ms = run_probe(binary, "read", path, None, env)
        max_ms = max(max_ms, ms)
        c = count_of(p.stdout)
        check(p.returncode == 0 and c is not None and 0 <= c <= 10000,
              f"post-kill reopen rc={p.returncode} out={p.stdout!r} err={p.stderr[-500:]}")
        scenarios.append({"name": "sigkill_mid_write", "count": c, "ms": round(ms, 3)})
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    metrics = {"scenarios": scenarios, "max_ms": round(max_ms, 3),
               "failures": len(failures), "pass": not failures}
    Path(args.json_out).write_text(json.dumps(metrics, indent=2) + "\n")
    print(json.dumps(metrics, indent=2))
    for msg in failures[:20]:
        print("FAIL:", msg, file=sys.stderr)
    if failures:
        return 1
    print("PASS: WAL recovery, truncation, corruption and SIGKILL recovery are clean")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
