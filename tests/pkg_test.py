#!/usr/bin/env python3
"""End-to-end package cache test: add, offline build, tamper detection."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))


def run(args, cwd, env=None, check=True):
    p = subprocess.run(args, cwd=cwd, env=env, capture_output=True, text=True)
    if check and p.returncode != 0:
        print(p.stdout)
        print(p.stderr, file=sys.stderr)
        raise SystemExit("command failed: %s" % " ".join(args))
    return p


def main():
    base = tempfile.mkdtemp(prefix="lyn-pkg-test-")
    try:
        repo = os.path.join(base, "pkg_repo")
        os.makedirs(os.path.join(repo, "src"))
        with open(os.path.join(repo, "src", "lib.lyn"), "w") as fh:
            fh.write("import other\n\nfn pkg_value() -> int {\n    return 7\n}\n")
        with open(os.path.join(repo, "src", "other.lyn"), "w") as fh:
            fh.write("fn pkg_other() -> int {\n    return 4\n}\n")
        run(["git", "init", "-q"], repo)
        run(["git", "config", "user.email", "pkg@example.com"], repo)
        run(["git", "config", "user.name", "pkg"], repo)
        run(["git", "add", "."], repo)
        run(["git", "commit", "-qm", "init"], repo)

        project = os.path.join(base, "app")
        run([LYN, "init", project], base)
        env = dict(os.environ)
        env["LYN_HOME"] = os.path.join(base, "share")
        env["LYN_PKG_DIR"] = os.path.join(base, "cache")
        run([LYN, "add", "file://" + repo], project, env=env)
        with open(os.path.join(project, "lyn.lock")) as fh:
            lock = fh.read()
        assert "sha256:" in lock and "rev = " in lock, lock
        cache = env["LYN_PKG_DIR"]
        shutil.rmtree(cache)
        run([LYN, "fetch"], project, env=env)
        assert os.path.isdir(cache) and os.listdir(cache), "fetch did not restore cache"
        with open(os.path.join(project, "src", "main.lyn"), "w") as fh:
            fh.write(
                "import std.io\nimport pkg_repo\n\n"
                "fn main() -> int {\n"
                "    io.println(pkg_value() + pkg_other() + 1)\n"
                "    return 0\n"
                "}\n"
            )
        run([LYN, "build", "src/main.lyn", "-o", "app", "--release", "--offline"],
            project, env=env)
        out = run([os.path.join(project, "app")], project, env=env).stdout.strip()
        assert out == "12", out

        cached = lock.split('path = "', 1)[1].split('"', 1)[0]
        with open(os.path.join(cached, "src", "lib.lyn"), "a") as fh:
            fh.write("\n// tampered\n")
        bad = run([LYN, "build", "src/main.lyn", "-o", "bad", "--release", "--offline"],
                  project, env=env, check=False)
        assert bad.returncode != 0, "offline build accepted a tampered cache"
        print("package test: ok")
        return 0
    finally:
        shutil.rmtree(base, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
