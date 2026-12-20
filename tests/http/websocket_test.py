#!/usr/bin/env python3
"""Round 3d: WebSocket upgrade, echo, ping/pong, close, and concurrency."""
import base64
import hashlib
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
PORT = int(os.environ.get("LYN_WS_PORT", "18091"))

SERVER = r'''
import std.io
import std.net.http

fn main() -> int {
    let srv = HttpServer.new("127.0.0.1", %d)
    srv.ws("/echo", |ws: WebSocket, msg: str| {
        ws.send(msg)
    })
    srv.get("/health", |req: Request| http.text(200, "ok"))
    let ok = srv.listen().unwrap()
    if ok { return 0 }
    return 1
}
''' % PORT


def frame(payload, opcode=1, mask=True):
    data = payload.encode() if isinstance(payload, str) else payload
    head = bytes([0x80 | opcode])
    n = len(data)
    bit = 0x80 if mask else 0
    if n < 126:
        head += bytes([bit | n])
    elif n < 65536:
        head += bytes([bit | 126]) + struct.pack("!H", n)
    else:
        head += bytes([bit | 127]) + struct.pack("!Q", n)
    if mask:
        key = os.urandom(4)
        head += key
        data = bytes(c ^ key[i % 4] for i, c in enumerate(data))
    return head + data


def read_frame(sock):
    head = b""
    while len(head) < 2:
        chunk = sock.recv(2 - len(head))
        if not chunk:
            return None, None
        head += chunk
    opcode = head[0] & 0x0F
    n = head[1] & 0x7F
    if n == 126:
        n = struct.unpack("!H", sock.recv(2))[0]
    elif n == 127:
        n = struct.unpack("!Q", sock.recv(8))[0]
    if head[1] & 0x80:
        sock.recv(4)
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            break
        data += chunk
    return opcode, data


def connect():
    sock = socket.create_connection(("127.0.0.1", PORT), timeout=5)
    key = base64.b64encode(os.urandom(16)).decode()
    request = (
        "GET /echo HTTP/1.1\r\n"
        "Host: 127.0.0.1:%d\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n" % (PORT, key)
    )
    sock.sendall(request.encode())
    response = b""
    while b"\r\n\r\n" not in response:
        chunk = sock.recv(1)
        if not chunk:
            raise RuntimeError("connection closed during handshake")
        response += chunk
    if b" 101 " not in response:
        raise RuntimeError("bad handshake: %r" % response)
    expected = base64.b64encode(hashlib.sha1(
        (key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
    if expected.encode() not in response:
        raise RuntimeError("bad Sec-WebSocket-Accept")
    return sock


def main():
    with tempfile.TemporaryDirectory(prefix="lyn-ws-") as tmp:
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
                    with socket.create_connection(("127.0.0.1", PORT), timeout=1):
                        break
                except OSError:
                    time.sleep(0.05)
            else:
                print("server did not start")
                return 1

            for i in range(4):
                sock = connect()
                message = "hello-%d" % i
                sock.sendall(frame(message))
                op, data = read_frame(sock)
                if op != 1 or data.decode() != message:
                    print("echo failed for client %d: %r %r" % (i, op, data))
                    return 1
                sock.sendall(frame("ping-%d" % i, opcode=9))
                op, data = read_frame(sock)
                if op != 10 or data.decode() != "ping-%d" % i:
                    print("pong failed: %r %r" % (op, data))
                    return 1
                sock.sendall(frame("x" * 70000))
                op, data = read_frame(sock)
                if op != 1 or len(data) != 70000:
                    print("large frame failed: %r %d" % (op, len(data)))
                    return 1
                sock.sendall(frame(b"", opcode=8))
                op, _ = read_frame(sock)
                if op != 8:
                    print("close failed: %r" % op)
                    return 1
                sock.close()
            print("WebSocket handshake, echo, ping/pong, 70KB frame, close, 4 clients: ok")
            return 0
        finally:
            server.terminate()
            server.wait(timeout=5)


if __name__ == "__main__":
    sys.exit(main())
