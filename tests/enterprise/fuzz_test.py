#!/usr/bin/env python3
"""Adversarial compiler-input audit.

Feeds 500+ mutated, deeply nested, truncated, oversized and non-UTF8 Lyn
sources through both `lyn verify --ai-json` and `lyn build`. A case passes when
the compiler exits cleanly (0 or 2), never crashes or hangs, and emits valid
JSON diagnostics for verify.
"""
import argparse
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LYN = ROOT / "lyn"

SEEDS = [
    b"import std.io\nfn main() -> int { io.println(\"ok\"); return 0 }\n",
    b"import std.io\nstruct P { x: int y: int invariant x >= 0 }\n"
    b"fn main() -> int { let p = P { x: 1, y: 2 }; io.println(p.x.to_str()); return 0 }\n",
    b"import std.io\nfn add(a: int, b: int) -> int requires a >= 0 ensures result >= 0 { return a + b }\n"
    b"fn main() -> int { io.println(add(1, 2).to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let base = 10; let f = |x: int| x + base; "
    b"io.println(f(2).to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let xs = [1, 2, 3]; let ys = map(xs, |x: int| x * 2); "
    b"io.println(ys[0].to_str()); return 0 }\n",
    b"import std.io\nimport std.json\nfn main() -> int { let j = json.decode(\"{\\\"n\\\":3}\"); "
    b"match j { ok(v) => io.println(json.get_int(v, \"n\").unwrap_or(0).to_str()), err(e) => io.println(e) } "
    b"return 0 }\n",
    b"import std.io\nimport std.map\nfn main() -> int { let mut m: Map<str, int> = map(); "
    b"m.set(\"a\", 1); io.println(m.get_or(\"a\", 0).to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let mut i = 0; while i < 3 { io.println(i.to_str()); i = i + 1 } "
    b"return 0 }\n",
    b"import std.io\nfn main() -> int { let s = \"caf\xc3\xa9 \xe2\x9c\x93\"; io.println(s); return 0 }\n",
    b"import std.io\nfn main() -> int { let xs = [1, 2, 3]; let mut sum = 0; "
    b"for x in xs { sum = sum + x }; io.println(sum.to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let r = match 2 { 1 => \"one\", 2 => \"two\", _ => \"other\" }; "
    b"io.println(r); return 0 }\n",
    b"import std.io\nfn main() -> int { let xs = [1, 2, 3]; let big = filter(xs, |x: int| x > 1); "
    b"io.println(len(big).to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let x = 1; let y = if x > 0 { 10 } else { 20 }; "
    b"io.println(y.to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let p = { name: \"ada\", age: 36 }; "
    b"io.println(p.name); return 0 }\n",
    b"import std.io\nfn main() -> int { let s = \"{1 + 2} items\"; io.println(s); return 0 }\n",
    b"import std.io\nfn main() -> int { let mut a = [1, 2]; a.push(3); io.println(len(a).to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { let x = 0; if x == 0 { io.println(\"zero\") } else { "
    b"io.println(\"other\") }; return 0 }\n",
    b"import std.io\nfn main() -> int { let x = 5; let y = x > 3 ? 1 : 0; io.println(y.to_str()); return 0 }\n",
    b"import std.io\nfn main() -> int { return 0 }\n",
    b"// comment only\nfn main() -> int { return 0 }\n",
]

DEEP = [
    b"(" * 20000 + b"1" + b")" * 20000,
    b"[" * 10000 + b"1" + b"]" * 10000,
    b"fn f() -> int { " + b"{" * 10000 + b"}" * 10000 + b" return 0 }\n",
    b"fn f() -> int { return " + b"!" * 20000 + b"1 }\n",
    b"fn f() -> int { return " + b"1 + " * 20000 + b"1 }\n",
    b"fn f(" + b",".join(b"a%d: int" % i for i in range(300)) + b") -> int { return 0 }\n",
    b"struct S {" + b" ".join(b"f%d: int" % i for i in range(300)) + b"}\n",
    b"fn f() -> int { return " + b"List<" * 300 + b"int" + b">" * 300 + b" }\n",
    b"fn f() -> int { return " + b"(" * 1000 + b"1" + b")" * 1000 + b" }\n",
    b"/*" + b"x" * 2_000_000 + b"*/\nfn main() -> int { return 0 }\n",
    b"\"" + b"A" * 2_000_000 + b"\"\n",
    b"\xef\xbb\xbfimport std.io\nfn main() -> int { return 0 }\n",
    b"import std.io\r\nfn main() -> int {\r\n  return 0\r\n}\r\n",
    b"fn main() -> int { return 0 }\x00\x01\x02\xff\n",
    b"import std.io\nfn main() -> int { let s = \"\xff\xfe\x80\"; io.println(s); return 0 }\n",
]


def mutate(data: bytes, rng: random.Random) -> bytes:
    b = bytearray(data)
    for _ in range(rng.randint(1, 10)):
        if not b:
            b = bytearray(b"fn main() -> int { return 0 }\n")
        op = rng.randrange(7)
        if op == 0:
            b[rng.randrange(len(b))] = rng.randrange(256)
        elif op == 1:
            p = rng.randrange(len(b) + 1)
            b[p:p] = bytes(rng.randrange(256) for _ in range(rng.randint(1, 32)))
        elif op == 2:
            p = rng.randrange(len(b))
            del b[p:p + rng.randint(1, min(32, len(b) - p))]
        elif op == 3:
            p = rng.randrange(len(b) + 1)
            b[p:p] = rng.choice([b"(", b"[", b"{", b"\"", b"/*", b"fn ", b"struct ", b"\xff", b"\x00"])
        elif op == 4:
            b = b[:rng.randrange(len(b) + 1)]
        elif op == 5:
            p = rng.randrange(len(b) + 1)
            chunk = bytes(b[rng.randrange(len(b)):][:rng.randint(1, 64)])
            b[p:p] = chunk
        else:
            p = rng.randrange(len(b))
            b[p:p] = rng.choice([b"requires true\n", b"ensures true\n", b"invariant true\n",
                                 b"import std.io\n", b"//\n"])
    return bytes(b)


def build_cases(rng: random.Random) -> list[bytes]:
    cases = list(SEEDS) + list(DEEP)
    for _ in range(180):
        cases.append(bytes(rng.randrange(256) for _ in range(rng.randint(1, 20000))))
    for _ in range(400):
        cases.append(mutate(rng.choice(SEEDS), rng))
    return cases


def run(cmd: list[str], timeout: float) -> tuple[int | None, str, str, float]:
    started = time.perf_counter()
    try:
        p = subprocess.run(cmd, capture_output=True, timeout=timeout)
        elapsed = (time.perf_counter() - started) * 1000.0
        return p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace"), elapsed
    except subprocess.TimeoutExpired:
        return None, "", "timeout", (time.perf_counter() - started) * 1000.0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cases", type=int, default=620)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--json-out", default=str(ROOT / "tests" / "enterprise" / "fuzz_results.json"))
    args = ap.parse_args()
    if not LYN.exists():
        print(f"FAIL: compiler not found at {LYN}; run make first", file=sys.stderr)
        return 2

    rng = random.Random(20261220)
    cases = build_cases(rng)[: args.cases]
    if len(cases) < 500:
        print(f"FAIL: need at least 500 cases, generated {len(cases)}", file=sys.stderr)
        return 2

    failures: list[str] = []
    stats = {
        "cases": len(cases),
        "verify_ok": 0,
        "verify_diagnostics": 0,
        "build_ok": 0,
        "build_rejected": 0,
        "max_verify_ms": 0.0,
        "max_build_ms": 0.0,
        "bytes": 0,
    }
    tmp = Path(tempfile.mkdtemp(prefix="lyn-fuzz-"))
    try:
        for i, data in enumerate(cases):
            stats["bytes"] += len(data)
            case_dir = tmp / f"case-{i}"
            case_dir.mkdir()
            src = case_dir / "case.lyn"
            src.write_bytes(data)
            out = case_dir / "case.bin"

            rc, stdout, stderr, ms = run([str(LYN), "verify", str(src), "--ai-json"], args.timeout)
            stats["max_verify_ms"] = max(stats["max_verify_ms"], ms)
            if rc is None:
                failures.append(f"case {i}: verify timeout ({len(data)} bytes)")
            elif rc < 0:
                failures.append(f"case {i}: verify crashed signal {-rc} ({len(data)} bytes)")
            else:
                try:
                    doc = json.loads(stdout)
                    valid_shape = (isinstance(doc, dict) and isinstance(doc.get("ok"), bool)
                                   and isinstance(doc.get("diagnostics"), list))
                except Exception as exc:
                    valid_shape = False
                    doc = None
                if not valid_shape:
                    failures.append(f"case {i}: verify emitted invalid JSON: {stdout[:120]!r}")
                elif rc == 0 and doc["ok"]:
                    stats["verify_ok"] += 1
                elif rc == 2 and not doc["ok"]:
                    stats["verify_diagnostics"] += 1
                else:
                    failures.append(f"case {i}: verify exit/status mismatch rc={rc} ok={doc['ok']}")

            if out.exists():
                out.unlink()
            rc2, _out, err2, ms2 = run([str(LYN), "build", str(src), "-o", str(out)], args.timeout)
            stats["max_build_ms"] = max(stats["max_build_ms"], ms2)
            if rc2 is None:
                failures.append(f"case {i}: build timeout ({len(data)} bytes)")
            elif rc2 < 0:
                failures.append(f"case {i}: build crashed signal {-rc2} ({len(data)} bytes)")
            elif rc2 == 0:
                if not out.exists() or out.stat().st_size == 0:
                    failures.append(f"case {i}: build claimed success without an output binary")
                else:
                    stats["build_ok"] += 1
            elif rc2 == 2:
                stats["build_rejected"] += 1
            else:
                failures.append(f"case {i}: build unclean exit {rc2}: {err2[:120]!r}")

            shutil.rmtree(case_dir, ignore_errors=True)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)

    stats["failures"] = len(failures)
    stats["pass"] = not failures
    Path(args.json_out).write_text(json.dumps(stats, indent=2) + "\n")
    print(json.dumps(stats, indent=2))
    for msg in failures[:40]:
        print("FAIL:", msg, file=sys.stderr)
    if failures:
        print(f"FAIL: {len(failures)} fuzz failures", file=sys.stderr)
        return 1
    print(f"PASS: {len(cases)} adversarial inputs, zero crashes/hangs, valid diagnostics")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
