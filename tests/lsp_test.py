#!/usr/bin/env python3
"""Round 5: LSP initialize, document analysis, hover, symbols, shutdown."""
import json
import os
import select
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
SOURCE = 'fn add(a: int, b: int) -> int\n    ensures result == a + b\n{\n    return a + b\n}\n'
URI = "file:///tmp/lsp_test.lyn"


def send(proc, payload):
    body = json.dumps(payload).encode()
    proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
    proc.stdin.flush()


def recv(proc, timeout=10):
    deadline = time.time() + timeout
    headers = b""
    while b"\r\n\r\n" not in headers:
        if time.time() > deadline:
            raise TimeoutError("LSP header timeout")
        r, _, _ = select.select([proc.stdout.fileno()], [], [], 0.2)
        if r:
            chunk = os.read(proc.stdout.fileno(), 1)
            if not chunk:
                raise EOFError("LSP closed stdout")
            headers += chunk
    length = 0
    for line in headers.split(b"\r\n"):
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":", 1)[1])
    body = b""
    while len(body) < length:
        chunk = os.read(proc.stdout.fileno(), length - len(body))
        if not chunk:
            raise EOFError("LSP closed stdout")
        body += chunk
    return json.loads(body)


def main():
    proc = subprocess.Popen([LYN, "lsp"], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        send(proc, {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                    "params": {"processId": None, "rootUri": None, "capabilities": {}}})
        init = recv(proc)
        assert init["id"] == 1
        assert init["result"]["capabilities"]["hoverProvider"] is True
        assert init["result"]["serverInfo"]["version"] == "1.3.0"
        send(proc, {"jsonrpc": "2.0", "method": "initialized", "params": {}})
        send(proc, {"jsonrpc": "2.0", "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": URI, "languageId": "lyn",
                                                "version": 1, "text": SOURCE}}})
        diag = recv(proc)
        assert diag["method"] == "textDocument/publishDiagnostics"
        send(proc, {"jsonrpc": "2.0", "id": 2, "method": "textDocument/hover",
                    "params": {"textDocument": {"uri": URI},
                               "position": {"line": 0, "character": 4}}})
        hover = recv(proc)
        assert hover["id"] == 2
        assert "requires" in hover["result"]["contents"]["value"] or "ensures" in hover["result"]["contents"]["value"]
        send(proc, {"jsonrpc": "2.0", "id": 3, "method": "textDocument/documentSymbol",
                    "params": {"textDocument": {"uri": URI}}})
        symbols = recv(proc)
        assert symbols["id"] == 3
        assert any(s["name"] == "add" for s in symbols["result"])
        send(proc, {"jsonrpc": "2.0", "id": 4, "method": "shutdown", "params": None})
        shutdown = recv(proc)
        assert shutdown["id"] == 4 and shutdown["result"] is None
        send(proc, {"jsonrpc": "2.0", "method": "exit", "params": None})
        proc.stdin.close()
        rc = proc.wait(timeout=5)
        if rc != 0:
            print(proc.stderr.read().decode())
            print("lsp exited %d" % rc)
            return 1
        print("LSP initialize/hover/symbols/shutdown/exit: ok")
        return 0
    except Exception as exc:
        print("LSP failure:", exc)
        print(proc.stderr.read().decode())
        return 1
    finally:
        if proc.poll() is None:
            proc.kill()


if __name__ == "__main__":
    sys.exit(main())
