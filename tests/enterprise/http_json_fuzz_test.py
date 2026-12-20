#!/usr/bin/env python3
"""HTTP/JSON boundary audit for std.net.http.

Starts a sanitizer-instrumented Lyn server and hammers it with malformed
requests, oversized headers/bodies, truncated bodies, pipelining, slow writes,
deep JSON, random JSON and a concurrent load burst. The server must stay alive,
return only expected statuses, and produce no sanitizer diagnostics.
"""
import argparse
import json
import os
import random
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LYN = ROOT / "lyn"
SERVER_SRC = ROOT / "tests" / "enterprise" / "http_fuzz_server.lyn"


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def recv_response(sock: socket.socket, timeout: float = 5.0):
    sock.settimeout(timeout)
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(65536)
        if not chunk:
            return None
        data += chunk
        if len(data) > 2_000_000:
            raise RuntimeError("response headers too large")
    head, _, rest = data.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    parts = lines[0].split()
    if len(parts) < 2 or not parts[1].isdigit():
        raise RuntimeError(f"bad status line: {lines[0]!r}")
    status = int(parts[1])
    headers = {}
    for line in lines[1:]:
        if b":" in line:
            k, v = line.split(b":", 1)
            headers[k.strip().lower()] = v.strip()
    clen = int(headers.get(b"content-length", b"0") or 0)
    body = rest
    while len(body) < clen:
        chunk = sock.recv(65536)
        if not chunk:
            break
        body += chunk
    return status, headers, body[:clen]


def one_request(port: int, payload: bytes, timeout: float = 5.0, half_close: bool = False):
    started = time.perf_counter()
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as s:
        s.sendall(payload)
        if half_close:
            s.shutdown(socket.SHUT_WR)
        resp = recv_response(s, timeout)
    return resp, (time.perf_counter() - started) * 1000.0


def request(port: int, method: str, path: str, body: bytes = b"", extra: bytes = b"",
            timeout: float = 5.0):
    payload = (f"{method} {path} HTTP/1.1\r\nHost: 127.0.0.1\r\n"
               f"Content-Length: {len(body)}\r\nConnection: keep-alive\r\n").encode() + extra + b"\r\n" + body
    return one_request(port, payload, timeout)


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
    ap.add_argument("--json-out", default=str(ROOT / "tests" / "enterprise" / "http_fuzz_results.json"))
    args = ap.parse_args()
    if not LYN.exists():
        print(f"FAIL: compiler not found at {LYN}", file=sys.stderr)
        return 2

    tmp = Path(tempfile.mkdtemp(prefix="lyn-http-fuzz-"))
    binary = tmp / "server"
    build = subprocess.run([str(LYN), "build", str(SERVER_SRC), "-o", str(binary),
                            "--asan", "--ubsan"], capture_output=True)
    if build.returncode != 0:
        print(build.stderr.decode("utf-8", "replace"), file=sys.stderr)
        return 2

    port = free_port()
    env = os.environ.copy()
    env["LYN_FUZZ_PORT"] = str(port)
    env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=1:allocator_may_return_null=1"
    env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    log = open(tmp / "server.log", "wb")
    proc = subprocess.Popen([str(binary)], env=env, stdout=log, stderr=subprocess.STDOUT)
    failures: list[str] = []
    latencies: list[float] = []
    statuses: dict[int, int] = {}
    total = 0

    def check(condition: bool, message: str) -> None:
        if not condition:
            failures.append(message)

    def do_request(method: str, path: str, body: bytes = b"", extra: bytes = b"",
                   timeout: float = 5.0, expect: tuple[int, ...] = (200,)):
        nonlocal total
        total += 1
        try:
            resp, ms = request(port, method, path, body, extra, timeout)
        except Exception as exc:
            failures.append(f"{method} {path}: transport error {exc!r}")
            return None
        latencies.append(ms)
        if resp is None:
            failures.append(f"{method} {path}: empty response")
            return None
        status, _headers, _body = resp
        statuses[status] = statuses.get(status, 0) + 1
        if status not in expect:
            failures.append(f"{method} {path}: status {status}, expected {expect}")
        return resp

    try:
        wait_ready(port, proc)
        rng = random.Random(20261220)

        # Valid and invalid JSON through the parser and encoder.
        valid = [b"{}", b"[]", b"null", b"true", b"false", b"0", b"-1", b"1.5",
                 b"\"hello\"", b"{\"a\":[1,2,{\"b\":null}],\"c\":\"caf\\u00e9\"}",
                 b"[" + b",".join(str(i).encode() for i in range(5000)) + b"]"]
        for body in valid:
            resp = do_request("POST", "/json", body)
            if resp:
                check(resp[2].startswith((b"{", b"[", b"\""))
                      or resp[2] in (b"null", b"true", b"false")
                      or resp[2].lstrip(b"-").replace(b".", b"", 1).isdigit(),
                      f"valid JSON body returned non-JSON: {resp[2][:80]!r}")
        invalid = [b"", b"{", b"[1,", b"{\"a\":}", b"nan", b"\xff\xfe\x80", b"tru",
                   b"1 2", b"\x00", b"[" * 200 + b"0" + b"]" * 200]
        for body in invalid:
            do_request("POST", "/json", body, expect=(400,))
        for _ in range(100):
            body = bytes(rng.randrange(256) for _ in range(rng.randint(0, 512)))
            try:
                json.loads(body.decode("utf-8"))
                valid_here = True
            except Exception:
                valid_here = False
            do_request("POST", "/json", body, expect=(200,) if valid_here else (400,))

        # Raw protocol edge cases.
        huge_header = b"GET /health HTTP/1.1\r\nHost: x\r\nX-Pad: " + b"A" * 40000 + b"\r\n\r\n"
        resp, _ = one_request(port, huge_header)
        check(resp is not None and resp[0] == 413, f"oversized header status {resp and resp[0]}")
        body = b"x" * 100
        huge_body = (b"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 9000000\r\n\r\n")
        resp, _ = one_request(port, huge_body)
        check(resp is not None and resp[0] == 413, f"oversized body status {resp and resp[0]}")
        dup = (b"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n"
               b"Content-Length: 1\r\n\r\nx")
        resp, _ = one_request(port, dup)
        check(resp is not None and resp[0] == 400, f"duplicate content-length status {resp and resp[0]}")
        te = b"POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"
        resp, _ = one_request(port, te)
        check(resp is not None and resp[0] == 400, f"transfer-encoding status {resp and resp[0]}")
        resp, _ = one_request(port, b"GET /health HTTP/1.1\r\nBadHeader\r\n\r\n")
        check(resp is not None and resp[0] == 400, f"bad header status {resp and resp[0]}")
        resp, _ = one_request(port, b"GARBAGE\r\n\r\n")
        check(resp is not None and resp[0] == 400, f"bad request line status {resp and resp[0]}")
        trunc = b"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 20\r\n\r\nshort"
        resp, _ = one_request(port, trunc, half_close=True)
        check(resp is not None and resp[0] == 400, f"truncated body status {resp and resp[0]}")
        resp, _ = one_request(port, b"GET /health HTTP/1.0\r\n\r\n")
        check(resp is not None and resp[0] == 200, f"HTTP/1.0 status {resp and resp[0]}")
        resp, _ = one_request(port, b"GET /health HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n")
        check(resp is not None and resp[0] == 200, f"connection close status {resp and resp[0]}")

        # Slow write and pipelined requests on one connection.
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            payload = b"GET /health HTTP/1.1\r\nHost: x\r\n\r\n"
            for b in payload:
                s.send(bytes([b]))
                time.sleep(0.002)
            resp = recv_response(s, 5)
            check(resp is not None and resp[0] == 200, "slow write failed")
        with socket.create_connection(("127.0.0.1", port), timeout=10) as s:
            s.sendall(b"GET /health HTTP/1.1\r\nHost: x\r\n\r\n"
                      b"POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabc")
            s.settimeout(5)
            data = b""
            try:
                while data.count(b"HTTP/1.1") < 2 or b"abc" not in data:
                    chunk = s.recv(65536)
                    if not chunk:
                        break
                    data += chunk
            except socket.timeout:
                pass
            check(data.count(b"HTTP/1.1 200") >= 2, "pipeline did not return two 200 responses")
            check(b"abc" in data, "pipeline echo body missing")

        # Concurrent load; the server must stay healthy.
        concurrent_failures: list[str] = []
        def worker(n: int):
            for _ in range(n):
                try:
                    resp, _ = request(port, "GET", "/health")
                    if resp is None or resp[0] != 200:
                        concurrent_failures.append("bad health response")
                except Exception as exc:
                    concurrent_failures.append(repr(exc))
        threads = [threading.Thread(target=worker, args=(20,)) for _ in range(10)]
        for t in threads: t.start()
        for t in threads: t.join()
        failures.extend(concurrent_failures[:5])

        # Rate limiter: 30 requests / 60s. Send 80 and expect a mix of 200/429.
        rate_statuses = []
        for _ in range(80):
            resp, _ = request(port, "POST", "/api/playground", b"x")
            if resp is None:
                rate_statuses.append(0)
            else:
                rate_statuses.append(resp[0])
                total += 1
        check(429 in rate_statuses, "rate limiter never returned 429")
        check(all(s in (200, 429) for s in rate_statuses), f"rate limiter returned unexpected statuses {set(rate_statuses)}")
        check(proc.poll() is None, f"server exited during audit rc={proc.returncode}")
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        log.close()

    server_log = (tmp / "server.log").read_text(errors="replace")
    for marker in ("AddressSanitizer", "runtime error:", "SUMMARY: UndefinedBehaviorSanitizer"):
        if marker in server_log:
            failures.append(f"sanitizer diagnostic: {marker}")
            break
    latencies.sort()
    p99 = latencies[min(len(latencies) - 1, int(len(latencies) * 0.99))] if latencies else 0.0
    stats = {
        "requests": total,
        "statuses": {str(k): v for k, v in sorted(statuses.items())},
        "rate_limit_statuses": {"200": rate_statuses.count(200), "429": rate_statuses.count(429)} if 'rate_statuses' in locals() else {},
        "p99_ms": round(p99, 3),
        "max_ms": round(max(latencies), 3) if latencies else 0.0,
        "failures": len(failures),
        "pass": not failures,
    }
    Path(args.json_out).write_text(json.dumps(stats, indent=2) + "\n")
    print(json.dumps(stats, indent=2))
    for msg in failures[:40]:
        print("FAIL:", msg, file=sys.stderr)
    if failures:
        return 1
    print(f"PASS: {total} HTTP requests, sanitizer-clean, server survived")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
