#!/usr/bin/env python3
"""Round 3b: token-bucket rate limiter returns 429 after the configured burst."""
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
SRC = os.path.join(ROOT, "tests", "http", "rate_limit_server.lyn")
BIN = os.path.join(ROOT, ".build", "rate_limit_server")
PORT = int(os.environ.get("LYN_RATE_PORT", "8098"))
BASE = "http://127.0.0.1:%d" % PORT
URL = BASE + "/api/playground"


def status(url=URL):
    try:
        with urllib.request.urlopen(url, timeout=5) as resp:
            return resp.status
    except urllib.error.HTTPError as exc:
        return exc.code


def main():
    subprocess.run([LYN, "build", SRC, "-o", BIN, "--release"], check=True)
    server = subprocess.Popen([BIN], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        for _ in range(100):
            try:
                if status(BASE + "/health") == 200:
                    break
            except OSError:
                time.sleep(0.05)
        else:
            print("server did not start")
            return 1

        codes = [status() for _ in range(5)]
        print("statuses:", codes)
        if codes[:3] != [200, 200, 200] or 429 not in codes[3:]:
            print("rate limit failed")
            return 1
        print("rate limit ok: burst of 3, then 429")
        return 0
    finally:
        server.terminate()
        server.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
