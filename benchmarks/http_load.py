#!/usr/bin/env python3
"""Keep-alive HTTP load generator used by run_benchmarks.sh.

Usage: http_load.py PORT REQUESTS CONCURRENCY [PATH]
Prints one JSON object with requests, seconds, req_per_sec, p50_ms, p99_ms.
"""
import asyncio
import json
import sys
import time


async def worker(port, path, count, latencies):
    reader, writer = await asyncio.open_connection("127.0.0.1", port)
    request = (
        f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1\r\n"
        "Connection: keep-alive\r\n\r\n"
    ).encode()
    for _ in range(count):
        started = time.perf_counter()
        writer.write(request)
        await writer.drain()
        status = await reader.readline()
        if not status.startswith(b"HTTP/1.1 200"):
            raise RuntimeError(f"unexpected status: {status!r}")
        length = 0
        while True:
            line = await reader.readline()
            if line in (b"\r\n", b"\n", b""):
                break
            key, _, value = line.decode("latin-1").partition(":")
            if key.strip().lower() == "content-length":
                length = int(value.strip())
        if length:
            await reader.readexactly(length)
        latencies.append((time.perf_counter() - started) * 1000.0)
    writer.close()
    await writer.wait_closed()


async def run(port, total, concurrency, path):
    per_worker = total // concurrency
    remainder = total % concurrency
    latencies = []
    started = time.perf_counter()
    tasks = [
        worker(port, path, per_worker + (1 if i < remainder else 0), latencies)
        for i in range(concurrency)
    ]
    await asyncio.gather(*tasks)
    elapsed = time.perf_counter() - started
    latencies.sort()
    return {
        "requests": total,
        "seconds": round(elapsed, 3),
        "req_per_sec": round(total / elapsed, 1),
        "p50_ms": round(latencies[len(latencies) // 2], 3),
        "p99_ms": round(latencies[int(len(latencies) * 0.99) - 1], 3),
    }


def main():
    port = int(sys.argv[1])
    total = int(sys.argv[2])
    concurrency = int(sys.argv[3])
    path = sys.argv[4] if len(sys.argv) > 4 else "/"
    print(json.dumps(asyncio.run(run(port, total, concurrency, path))))


if __name__ == "__main__":
    main()
