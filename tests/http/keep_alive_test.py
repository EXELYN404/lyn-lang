#!/usr/bin/env python3
"""Keep-alive regression: reuse one HTTP/1.1 socket, close HTTP/1.0 cleanly."""
import http.client
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
PORT = int(os.environ.get("LYN_KEEPALIVE_PORT", "8096"))


def read_http10():
    s = socket.create_connection(("127.0.0.1", PORT), timeout=2)
    s.sendall(b"GET /health HTTP/1.0\r\nHost: localhost\r\n\r\n")
    s.settimeout(2)
    chunks = []
    while True:
        try:
            data = s.recv(4096)
        except socket.timeout:
            s.close()
            return None
        if not data:
            break
        chunks.append(data)
    s.close()
    return b"".join(chunks)


def main():
    work = os.path.join(ROOT, ".build", "http")
    os.makedirs(work, exist_ok=True)
    binary = os.path.join(work, "server")
    build = subprocess.run(
        [LYN, "build", os.path.join(ROOT, "tests", "http", "server.lyn"),
         "-o", binary, "--release"],
        capture_output=True, text=True)
    if build.returncode != 0:
        print(build.stderr)
        return 1
    server = subprocess.Popen([binary], env=dict(os.environ, LYN_PORT=str(PORT)),
                              stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    try:
        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                probe = http.client.HTTPConnection("127.0.0.1", PORT, timeout=0.5)
                probe.request("GET", "/health")
                if probe.getresponse().status == 200:
                    probe.close()
                    break
                probe.close()
            except OSError:
                time.sleep(0.05)
        else:
            print("server did not start")
            return 1

        conn = http.client.HTTPConnection("127.0.0.1", PORT, timeout=3)
        for i in range(5):
            conn.request("GET", "/health", headers={"Connection": "keep-alive"})
            resp = conn.getresponse()
            body = resp.read()
            if resp.status != 200 or b'"ok":true' not in body:
                print("keep-alive request %d failed: %d %r" % (i + 1, resp.status, body))
                return 1
            if resp.getheader("Connection", "").lower() != "keep-alive":
                print("keep-alive response header missing on request %d" % (i + 1))
                return 1
        conn.close()

        raw = read_http10()
        if raw is None:
            print("HTTP/1.0 response did not close the socket")
            return 1
        if b"200" not in raw.split(b"\r\n", 1)[0]:
            print("HTTP/1.0 request failed: %r" % raw[:120])
            return 1
        if b"Connection: close" not in raw:
            print("HTTP/1.0 response did not advertise Connection: close")
            return 1

        print("keep-alive ok: 5 reused HTTP/1.1 requests, HTTP/1.0 closed cleanly")
        return 0
    finally:
        server.terminate()
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()


if __name__ == "__main__":
    sys.exit(main())
