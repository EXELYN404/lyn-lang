#!/usr/bin/env python3
"""WebAssembly/WASI target: module shape, execution, and contract rejection."""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
EXAMPLE = os.path.join(ROOT, "examples", "wasm_hello", "src", "main.lyn")


def run(args, **kw):
    return subprocess.run([LYN] + args, capture_output=True, text=True,
                          errors="replace", **kw)


def available():
    return shutil.which("clang") is not None and os.path.isdir("/usr/include/wasm32-wasi")


def main():
    if not available():
        print("wasm: skipped (clang/wasi-libc not installed)")
        return 0

    with tempfile.TemporaryDirectory(prefix="lyn-wasm-") as tmp:
        wasm = os.path.join(tmp, "hello.wasm")
        cfile = os.path.join(tmp, "hello.c")
        p = run(["build", EXAMPLE, "--target", "wasm32-wasi", "-o", wasm])
        if p.returncode != 0:
            print("wasm build failed")
            print(p.stderr)
            return 1
        p = run(["build", EXAMPLE, "--target", "wasm32-wasi", "--emit-c", cfile])
        if p.returncode != 0:
            print("emit-c failed")
            print(p.stderr)
            return 1
        with open(wasm, "rb") as fh:
            magic = fh.read(4)
        if magic != b"\x00asm" or os.path.getsize(wasm) < 1000:
            print("wasm output is not a valid module")
            return 1
        with open(cfile, encoding="utf-8") as fh:
            generated = fh.read()
        if "int main(" not in generated:
            print("emitted C has no main")
            return 1

        p = run(["run", EXAMPLE, "--target", "wasm32-wasi"])
        if p.returncode != 0 or "wasm says 42" not in p.stdout:
            print("wasm execution failed")
            print(p.stdout)
            print(p.stderr)
            return 1

        args_src = os.path.join(tmp, "args.lyn")
        with open(args_src, "w", encoding="utf-8") as fh:
            fh.write('''import std.io\nfn main() -> int {\n    let a = io.args()\n    io.println("argc={a.len()} first={a.get(0)}")\n    return 0\n}\n''')
        p = run(["run", args_src, "--target", "wasm32-wasi", "--", "one", "two"])
        if p.returncode != 0 or "argc=2 first=one" not in p.stdout:
            print("wasm argv forwarding failed")
            print(p.stdout)
            print(p.stderr)
            return 1

        env_src = os.path.join(tmp, "env.lyn")
        with open(env_src, "w", encoding="utf-8") as fh:
            fh.write("import std.io\nfn main() -> int {\n"
                     "    let v = io.env(\"LYN_WASM_ENV\")\n"
                     "    let text = v.unwrap_or(\"missing\")\n"
                     "    io.println(\"env={text}\")\n"
                     "    return 0\n}\n")
        p = run(["run", env_src, "--target", "wasm32-wasi"],
                env=dict(os.environ, LYN_WASM_ENV="propagated"))
        if p.returncode != 0 or "env=propagated" not in p.stdout:
            print("wasm environment forwarding failed")
            print(p.stdout)
            print(p.stderr)
            return 1

        ffi_src = os.path.join(tmp, "ffi.lyn")
        with open(ffi_src, "w", encoding="utf-8") as fh:
            fh.write('''@link("c")\nextern "C" fn strlen(s: cstr) -> int\nfn main() -> int { return 0 }\n''')
        p = run(["build", ffi_src, "--target", "wasm32-wasi", "-o",
                 os.path.join(tmp, "ffi.wasm")])
        if p.returncode == 0 or "native-only" not in p.stderr:
            print("wasm accepted native-only C FFI")
            print(p.stderr)
            return 1

        bad = os.path.join(tmp, "contract.lyn")
        with open(bad, "w", encoding="utf-8") as fh:
            fh.write('''fn positive(n: int) -> int\n'''
                     '''    requires n > 0\n'''
                     '''    ensures result == n\n'''
                     '''{\n    return n\n}\n\n'''
                     '''fn negative() -> int {\n    return 0 - 1\n}\n\n'''
                     '''fn main() -> int {\n    return positive(negative())\n}\n''')
        p = run(["run", bad, "--target", "wasm32-wasi"])
        if p.returncode == 0 or "contract violation" not in p.stderr:
            print("wasm contract was not enforced")
            print(p.stdout)
            print(p.stderr)
            return 1

    print("WebAssembly module, WASI execution, emit-c, and contracts: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
