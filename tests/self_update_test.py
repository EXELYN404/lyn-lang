#!/usr/bin/env python3
"""Self-update checks, atomic install, offline errors, and checksum rejection."""
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LYN = ROOT / "lyn"
ASSET = "lyn-linux-x86_64.tar.gz"


class ReleaseState:
    def __init__(self):
        self.latest = "v1.2.0"
        self.tarball = b""
        self.checksum = ""
        self.bad_checksum = False


class ReleaseHandler(BaseHTTPRequestHandler):
    state = None

    def do_GET(self):
        path = self.path.split("?", 1)[0]
        if path.endswith("/releases/latest"):
            body = json.dumps({"tag_name": self.state.latest}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
        elif path.endswith("/" + ASSET):
            body = self.state.tarball
            self.send_response(200)
            self.send_header("Content-Type", "application/gzip")
        elif path.endswith(".sha256"):
            body = ("0" * 64 + "  " + ASSET + "\n").encode() \
                if self.state.bad_checksum else self.state.checksum.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
        else:
            body = b"not found\n"
            self.send_response(404)
            self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


def release_tarball(tag):
    buf = io.BytesIO()
    files = {
        "bin/lyn": (LYN.read_bytes(), 0o755),
        "runtime/version.txt": (f"new-runtime-{tag}\n".encode(), 0o644),
        "std/version.txt": (f"new-std-{tag}\n".encode(), 0o644),
        "editors/version.txt": (f"new-editors-{tag}\n".encode(), 0o644),
        "SPEC.md": (f"# Lyn release {tag}\n".encode(), 0o644),
    }
    with tarfile.open(fileobj=buf, mode="w:gz") as tar:
        for name, (data, mode) in files.items():
            info = tarfile.TarInfo(f"lyn-linux-x86_64/{name}")
            info.size = len(data)
            info.mode = mode
            tar.addfile(info, io.BytesIO(data))
    return buf.getvalue()


def make_prefix(base):
    prefix = base / "prefix"
    (prefix / "bin").mkdir(parents=True)
    shutil.copy2(LYN, prefix / "bin" / "lyn")
    (prefix / "bin" / "lyn").chmod(0o755)
    share = prefix / "share" / "lyn"
    for name in ("runtime", "std", "editors"):
        (share / name).mkdir(parents=True)
        (share / name / "version.txt").write_text("old-" + name + "\n")
    (share / "SPEC.md").write_text("# old spec\n")
    return prefix


def run(args, env):
    return subprocess.run(args, capture_output=True, text=True, env=env, timeout=120)


def main():
    if not LYN.exists():
        print("self update test: build lyn first", file=sys.stderr)
        return 2

    version = subprocess.run([str(LYN), "version"], capture_output=True,
                             text=True, check=True).stdout.split()[1]
    state = ReleaseState()
    ReleaseHandler.state = state
    server = ThreadingHTTPServer(("127.0.0.1", 0), ReleaseHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base_url = "http://127.0.0.1:%d" % server.server_port

    base = Path(tempfile.mkdtemp(prefix="lyn-self-update-"))
    try:
        common = os.environ.copy()
        for key in ("LYN_HOME", "LYN_PREFIX", "LYN_API_URL", "LYN_RELEASE_URL",
                    "LYN_REPO"):
            common.pop(key, None)
        common["LYN_API_URL"] = base_url
        common["LYN_REPO"] = "Exelyn-Research/lyn-lang"
        common["NO_PROXY"] = "127.0.0.1,localhost"
        common["no_proxy"] = common["NO_PROXY"]

        state.latest = "v" + version
        p = run([str(LYN), "update", "--check"], common)
        assert p.returncode == 0, p.stdout + p.stderr
        assert f"lyn {version} is already up to date" in p.stdout, p.stdout

        state.latest = "v999.0.0"
        p = run([str(LYN), "upgrade", "--check"], common)
        assert p.returncode == 0, p.stdout + p.stderr
        assert f"lyn {version} can update to v999.0.0" in p.stdout, p.stdout

        tag = "v1.0.2" if version != "1.0.2" else "v0.0.1"
        state.latest = tag
        state.tarball = release_tarball(tag)
        state.checksum = hashlib.sha256(state.tarball).hexdigest() + "  " + ASSET + "\n"
        prefix = make_prefix(base)
        env = dict(common)
        env["LYN_RELEASE_URL"] = base_url + "/" + ASSET
        p = run([str(prefix / "bin" / "lyn"), "update", "--version", tag], env)
        assert p.returncode == 0, p.stdout + p.stderr
        assert "lyn: updated" in p.stdout and "status" in p.stdout, p.stdout
        share = prefix / "share" / "lyn"
        assert (share / "runtime" / "version.txt").read_text() == f"new-runtime-{tag}\n"
        assert (share / "std" / "version.txt").read_text() == f"new-std-{tag}\n"
        assert (share / "editors" / "version.txt").read_text() == f"new-editors-{tag}\n"
        assert (share / "SPEC.md").read_text() == f"# Lyn release {tag}\n"
        assert (prefix / "bin" / "lyn").read_bytes() == LYN.read_bytes()

        latest = "v999.0.0"
        state.latest = latest
        state.tarball = release_tarball(latest)
        state.checksum = hashlib.sha256(state.tarball).hexdigest() + "  " + ASSET + "\n"
        p = run([str(prefix / "bin" / "lyn"), "update"], env)
        assert p.returncode == 0, p.stdout + p.stderr
        assert (share / "runtime" / "version.txt").read_text() == f"new-runtime-{latest}\n"
        assert subprocess.run([str(prefix / "bin" / "lyn"), "version"],
                              capture_output=True, text=True).stdout.startswith("lyn " + version)

        offline = dict(common)
        offline["LYN_API_URL"] = "http://127.0.0.1:1"
        p = run([str(LYN), "update", "--check"], offline)
        assert p.returncode != 0 and "cannot query releases" in p.stderr, p.stderr

        old_spec = (share / "SPEC.md").read_text()
        bad = dict(env)
        bad["LYN_RELEASE_URL"] = "http://127.0.0.1:1/" + ASSET
        p = run([str(prefix / "bin" / "lyn"), "update", "--version", tag], bad)
        assert p.returncode != 0 and "cannot download" in p.stderr, p.stderr
        assert (share / "SPEC.md").read_text() == old_spec

        state.bad_checksum = True
        p = run([str(prefix / "bin" / "lyn"), "update", "--version", tag], env)
        assert p.returncode != 0 and "checksum verification failed" in p.stderr, p.stderr
        assert (share / "SPEC.md").read_text() == old_spec
        assert (prefix / "bin" / "lyn").read_bytes() == LYN.read_bytes()

        print("self update test: ok")
        return 0
    finally:
        server.shutdown()
        server.server_close()
        shutil.rmtree(base, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
