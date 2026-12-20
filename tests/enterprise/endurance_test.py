#!/usr/bin/env python3
"""Accelerated endurance / soak audit.

Runs a sanitizer-instrumented Lyn HTTP server under sustained keep-alive load
and samples RSS. The audit fails on request errors, server death, sanitizer
diagnostics, or unbounded memory growth.
"""
import argparse
import http.client
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LYN = ROOT / "lyn"
SRC = ROOT / "tests" / "enterprise" / "http_fuzz_server.lyn"


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def rss_kb(pid: int) -> int:
    try:
        for line in Path(f"/proc/{pid}/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1])
    except OSError:
        pass
    return 0


def wait_ready(port: int, proc: subprocess.Popen, timeout: float = 15.0) -> None:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"server exited early rc={proc.returncode}")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.25):
                return
        except OSError:
            time.sleep(0.05)
    raise RuntimeError("server did not become ready")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=float, default=20.0)
    ap.add_argument("--threads", type=int, default=8)
    ap.add_argument("--json-out", default=str(ROOT / "tests" / "enterprise" / "endurance_results.json"))
    args = ap.parse_args()
    if not LYN.exists():
        print(f"FAIL: compiler not found at {LYN}", file=sys.stderr)
        return 2
    tmp = Path(tempfile.mkdtemp(prefix="lyn-endurance-"))
    binary = tmp / "server"
    build = subprocess.run([str(LYN), "build", str(SRC), "-o", str(binary),
                            "--release"], capture_output=True, text=True)
    if build.returncode != 0:
        print(build.stderr, file=sys.stderr)
        return 2

    port = free_port()
    env = os.environ.copy()
    env["LYN_FUZZ_PORT"] = str(port)
    env["ASAN_OPTIONS"] = "detect_leaks=0:quarantine_size_mb=32:abort_on_error=1:allocator_may_return_null=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    log_path = tmp / "server.log"
    log = open(log_path, "wb")
    proc = subprocess.Popen([str(binary)], env=env, stdout=log, stderr=subprocess.STDOUT)
    failures = []
    latencies = []
    lock = threading.Lock()
    stop = threading.Event()
    errors = []
    requests = 0
    rss_samples = []

    def worker():
        nonlocal requests
        conn = None
        while not stop.is_set():
            try:
                if conn is None:
                    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                started = time.perf_counter()
                conn.request("GET", "/health")
                resp = conn.getresponse()
                body = resp.read()
                ms = (time.perf_counter() - started) * 1000.0
                with lock:
                    latencies.append(ms)
                    requests += 1
                    if resp.status != 200 or body != b'ok':
                        errors.append(f"status={resp.status} body={body[:80]!r}")
            except Exception as exc:
                with lock:
                    errors.append(repr(exc))
                try:
                    if conn:
                        conn.close()
                except Exception:
                    pass
                conn = None
                time.sleep(0.01)
        if conn:
            conn.close()

    try:
        wait_ready(port, proc)
        time.sleep(0.5)
        base_rss = rss_kb(proc.pid)
        threads = [threading.Thread(target=worker, daemon=True) for _ in range(args.threads)]
        for t in threads:
            t.start()
        end = time.time() + args.seconds
        while time.time() < end:
            rss_samples.append(rss_kb(proc.pid))
            if proc.poll() is not None:
                failures.append(f"server died rc={proc.returncode}")
                break
            time.sleep(0.25)
        stop.set()
        for t in threads:
            t.join(timeout=5)
        if proc.poll() is not None:
            failures.append(f"server did not survive soak rc={proc.returncode}")
        if errors:
            failures.append(f"{len(errors)} request errors, first={errors[:3]}")
        if requests < args.seconds * args.threads * 5:
            failures.append(f"throughput too low: {requests} requests in {args.seconds}s")
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        log.close()

    server_log = log_path.read_text(errors="replace")
    for marker in ("AddressSanitizer", "runtime error:", "SUMMARY: UndefinedBehaviorSanitizer", "Segmentation fault"):
        if marker in server_log:
            failures.append(f"sanitizer diagnostic: {marker}")
            break
    rss_samples = [x for x in rss_samples if x > 0]
    start_rss = rss_samples[0] if rss_samples else base_rss
    max_rss = max(rss_samples) if rss_samples else base_rss
    end_rss = rss_samples[-1] if rss_samples else base_rss
    growth_mb = (end_rss - start_rss) / 1024.0
    if growth_mb > 32.0:
        failures.append(f"RSS grew {growth_mb:.1f} MB during soak")
    latencies.sort()
    p99 = latencies[min(len(latencies) - 1, int(len(latencies) * 0.99))] if latencies else 0.0
    metrics = {
        "seconds": args.seconds,
        "threads": args.threads,
        "requests": requests,
        "req_per_sec": round(requests / args.seconds, 1),
        "p99_ms": round(p99, 3),
        "max_ms": round(max(latencies), 3) if latencies else 0.0,
        "rss_start_kb": start_rss,
        "rss_end_kb": end_rss,
        "rss_max_kb": max_rss,
        "rss_growth_mb": round(growth_mb, 2),
        "errors": len(errors),
        "failures": len(failures),
        "pass": not failures,
    }
    Path(args.json_out).write_text(json.dumps(metrics, indent=2) + "\n")
    print(json.dumps(metrics, indent=2))
    for msg in failures[:20]:
        print("FAIL:", msg, file=sys.stderr)
    if failures:
        return 1
    print("PASS: sustained HTTP soak completed with stable RSS and no sanitizer errors")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
