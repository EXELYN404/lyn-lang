#!/usr/bin/env python3
"""Capturing lambdas retain local state used by HTTP route handlers."""
import os
import subprocess
import sys
import tempfile
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
PORT = int(os.environ.get("LYN_CLOSURE_PORT", "18092"))

SERVER = r'''
import std.io
import std.net.http

fn main() -> int {
    let greeting = "captured-hello"
    let status = 201
    let srv = HttpServer.new("127.0.0.1", %d)
    srv.get("/greet", |req: Request| http.text(status, greeting))
    srv.get("/echo", |req: Request| http.text(200, req.query("x").unwrap_or("missing")))
    let ok = srv.listen().unwrap()
    if ok { return 0 }
    return 1
}
''' % PORT


def get(path):
    with urllib.request.urlopen("http://127.0.0.1:%d%s" % (PORT, path), timeout=5) as res:
        return res.status, res.read().decode()


def main():
    with tempfile.TemporaryDirectory(prefix="lyn-closure-") as tmp:
        src = os.path.join(tmp, "server.lyn")
        binary = os.path.join(tmp, "server")
        with open(src, "w", encoding="utf-8") as fh:
            fh.write(SERVER)
        subprocess.run([LYN, "build", src, "-o", binary, "--release"], check=True)
        server = subprocess.Popen([binary], stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        try:
            for _ in range(100):
                try:
                    get("/greet")
                    break
                except OSError:
                    time.sleep(0.05)
            else:
                print("server did not start")
                return 1
            status, body = get("/greet")
            if status != 201 or body != "captured-hello":
                print("captured route failed: %r %r" % (status, body))
                return 1
            status, body = get("/echo?x=abc")
            if status != 200 or body != "abc":
                print("captured query failed: %r %r" % (status, body))
                return 1
            print("capturing HTTP route lambdas: ok")
            return 0
        finally:
            server.terminate()
            server.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
