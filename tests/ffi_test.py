#!/usr/bin/env python3
"""C FFI: direct calls, string marshaling, contracts, and ASan cleanliness."""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
EXAMPLE = os.path.join(ROOT, "examples", "ffi_libc", "src", "main.lyn")


def run(args, **kw):
    return subprocess.run([LYN] + args, capture_output=True, text=True,
                          errors="replace", **kw)


def main():
    p = run(["run", EXAMPLE])
    if (p.returncode != 0 or "strlen=7" not in p.stdout or
            "cos0=1" not in p.stdout or "ptr_alloc=true" not in p.stdout):
        print("FFI example failed")
        print(p.stdout)
        print(p.stderr)
        return 1

    with tempfile.TemporaryDirectory(prefix="lyn-ffi-") as tmp:
        bad = os.path.join(tmp, "null.lyn")
        with open(bad, "w", encoding="utf-8") as fh:
            fh.write('''extern "C" fn strlen(s: cstr) -> int\n'''
                     '''    requires s != null\n\n'''
                     '''fn main() -> int {\n'''
                     '''    io.println("before")\n'''
                     '''    let n = strlen(null)\n'''
                     '''    io.println("after {n}")\n'''
                     '''    return 0\n}\n''')
        p = run(["run", bad])
        if p.returncode == 0 or "requires `s != null`" not in p.stderr:
            print("null pointer was not rejected by the contract")
            print(p.stdout)
            print(p.stderr)
            return 1

        app = os.path.join(tmp, "ffi-asan")
        env = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=1")
        p = run(["build", EXAMPLE, "-o", app, "--asan"], env=env)
        if p.returncode != 0:
            print("ASan FFI build failed")
            print(p.stderr)
            return 1
        p = subprocess.run([app], capture_output=True, text=True, errors="replace",
                           env=env)
        if p.returncode != 0 or "strlen=7" not in p.stdout:
            print("ASan FFI run failed")
            print(p.stdout)
            print(p.stderr)
            return 1

    print("FFI calls, cstr marshaling, contract rejection, and ASan: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
