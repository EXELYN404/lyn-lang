#!/usr/bin/env python3
"""Round 3: concurrency + load test against a Lyn HTTP server.

Starts the compiled server, fires N requests with C concurrent in-flight
connections, and verifies every response body and status.
"""
import asyncio
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
PORT = int(os.environ.get("LYN_TEST_PORT", "8097"))
N = int(os.environ.get("LYN_LOAD_N", "2000"))
CONC = int(os.environ.get("LYN_LOAD_CONC", "100"))

ROUTES = [
    ("GET", "/health", None, b'"ok":true'),
    ("GET", "/users/7", None, b'"id":"7"'),
    ("GET", "/stats", None, b'"sum":499500'),
    ("POST", "/echo", b'{"name":"agent-42"}', b'"hello":"agent-42"'),
]


async def one_request(method, path, body, expect):
    reader, writer = await asyncio.open_connection("127.0.0.1", PORT)
    payload = body or b""
    head = ("%s %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
            "Content-Length: %d\r\nContent-Type: application/json\r\n\r\n"
            % (method, path, len(payload))).encode()
    writer.write(head + payload)
    await writer.drain()
    raw = await reader.read()
    writer.close()
    try:
        await writer.wait_closed()
    except Exception:
        pass
    if not raw.startswith(b"HTTP/1.1 200"):
        return False, raw[:80]
    if expect not in raw:
        return False, raw[-120:]
    return True, raw


async def worker(sem, idx, stats):
    async with sem:
        method, path, body, expect = ROUTES[idx % len(ROUTES)]
        t0 = time.perf_counter()
        ok, info = await one_request(method, path, body, expect)
        dt = (time.perf_counter() - t0) * 1000
        stats.append((ok, dt, info))


def main():
    work = os.path.join(ROOT, ".build", "http")
    os.makedirs(work, exist_ok=True)
    binary = os.path.join(work, "server")
    build = subprocess.run([LYN, "build", os.path.join(ROOT, "tests", "http", "server.lyn"),
                            "-o", binary, "--release"], capture_output=True, text=True)
    if build.returncode != 0:
        print(build.stderr)
        return 1
    srv = subprocess.Popen([binary], env=dict(os.environ, LYN_PORT=str(PORT)),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    time.sleep(0.7)
    try:
        async def run():
            sem = asyncio.Semaphore(CONC)
            stats = []
            t0 = time.perf_counter()
            await asyncio.gather(*(worker(sem, i, stats) for i in range(N)))
            return stats, time.perf_counter() - t0
        stats, elapsed = asyncio.run(run())
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=3)
        except subprocess.TimeoutExpired:
            srv.kill()
    ok = sum(1 for s in stats if s[0])
    lat = sorted(s[1] for s in stats)
    p50 = lat[len(lat) // 2]
    p99 = lat[int(len(lat) * 0.99)]
    print("requests   : %d" % N)
    print("concurrent : %d" % CONC)
    print("ok         : %d" % ok)
    print("failed     : %d" % (N - ok))
    print("elapsed    : %.2fs" % elapsed)
    print("throughput : %.0f req/s" % (N / elapsed))
    print("latency    : p50 %.1fms  p99 %.1fms" % (p50, p99))
    for s in stats:
        if not s[0]:
            print("failure sample:", s[2])
            break
    return 0 if ok == N else 1


if __name__ == "__main__":
    sys.exit(main())
