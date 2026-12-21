#!/usr/bin/env python3
"""Lyn test harness.

Each tests/lang/*.lyn file starts with a header block:

    // MODE: run            (run | verify)
    // EXIT: 0
    // STDOUT: exact line
    // STDERR_CONTAINS: text
    // VERIFY_CODE: E2003
    // VERIFY_OK: true

Anything after the header is the program.
"""
import json
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LYN = os.environ.get("LYN", os.path.join(ROOT, "lyn"))
TESTDIR = os.path.join(ROOT, "tests", "lang")
SUPPORT = os.path.join(TESTDIR, "support")


def parse_header(path):
    meta = {"stdout": [], "stderr": [], "codes": []}
    body = []
    in_header = True
    with open(path, "r", encoding="utf-8") as fh:
        for line in fh:
            s = line.strip()
            if in_header and s.startswith("//"):
                if ":" in s:
                    key, val = s[2:].split(":", 1)
                    key = key.strip().upper()
                    val = val.strip()
                    if key == "MODE":
                        meta["mode"] = val
                    elif key == "EXIT":
                        meta["exit"] = int(val)
                    elif key == "STDOUT":
                        meta["stdout"].append(val)
                    elif key == "STDERR_CONTAINS":
                        meta["stderr"].append(val)
                    elif key == "VERIFY_CODE":
                        meta["codes"].append(val)
                    elif key == "VERIFY_OK":
                        meta["verify_ok"] = val == "true"
                continue
            if s == "" and not body:
                continue
            in_header = False
            body.append(line)
    meta.setdefault("mode", "run")
    meta.setdefault("exit", 0)
    meta.setdefault("verify_ok", None)
    return meta, "".join(body)


def run_case(path):
    name = os.path.basename(path)
    meta, src = parse_header(path)
    work = os.path.join(ROOT, ".build", "tests")
    os.makedirs(work, exist_ok=True)
    if os.path.isdir(SUPPORT):
        for support in os.listdir(SUPPORT):
            if support.endswith(".lyn"):
                shutil.copy2(os.path.join(SUPPORT, support), os.path.join(work, support))
    prog = os.path.join(work, name)
    with open(prog, "w", encoding="utf-8") as fh:
        fh.write(src)

    problems = []
    if meta["mode"] == "verify" or meta["codes"] or meta["verify_ok"] is not None:
        p = subprocess.run([LYN, "verify", prog, "--ai-json"], capture_output=True,
                           text=True)
        try:
            doc = json.loads(p.stdout)
        except json.JSONDecodeError:
            return ["verify produced invalid JSON: %r" % p.stdout[:200]]
        got = {d["code"] for d in doc["diagnostics"]}
        for code in meta["codes"]:
            if code not in got:
                problems.append("missing diagnostic %s (got %s)" % (code, sorted(got)))
        if meta["verify_ok"] is True and not doc["ok"]:
            problems.append("expected verify ok, got errors: %s" % sorted(got))
        if meta["verify_ok"] is False and doc["ok"]:
            problems.append("expected verify to fail, but it passed")
        if meta["mode"] == "verify":
            return problems

    p = subprocess.run([LYN, "run", prog], capture_output=True, text=True,
                       env=dict(os.environ, LYN_AI_JSON="0"))
    if p.returncode != meta["exit"]:
        problems.append("exit %d != expected %d (stderr: %s)"
                        % (p.returncode, meta["exit"], p.stderr.strip()[:300]))
    out_lines = p.stdout.rstrip("\n").split("\n") if p.stdout.strip() else []
    for i, want in enumerate(meta["stdout"]):
        got = out_lines[i] if i < len(out_lines) else "<missing>"
        if got != want:
            problems.append("stdout[%d] %r != %r" % (i, got, want))
    if meta["stdout"] and len(out_lines) != len(meta["stdout"]):
        problems.append("stdout has %d lines, expected %d: %r"
                        % (len(out_lines), len(meta["stdout"]), out_lines))
    for want in meta["stderr"]:
        if want not in p.stderr:
            problems.append("stderr missing %r (got %r)" % (want, p.stderr.strip()[:300]))
    return problems


def verify_directory_regression():
    """Directory verification discovers nested .lyn files without crashing."""
    work = os.path.join(ROOT, ".build", "verify-dir")
    shutil.rmtree(work, ignore_errors=True)
    nested = os.path.join(work, "nested")
    os.makedirs(nested)
    with open(os.path.join(work, "main.lyn"), "w", encoding="utf-8") as fh:
        fh.write("fn main() -> int { return 0 }\n")
    with open(os.path.join(nested, "helper.lyn"), "w", encoding="utf-8") as fh:
        fh.write("fn helper(x: int) -> int\n"
                 "    requires x >= 0\n"
                 "    ensures result >= 0\n"
                 "{ return x + 1 }\n")

    problems = []
    text = subprocess.run([LYN, "verify", work], capture_output=True, text=True)
    if text.returncode != 0:
        problems.append("directory verify exit %d: %s" %
                        (text.returncode, (text.stderr or text.stdout)[:300]))
    if "verified 2 file(s)" not in text.stdout:
        problems.append("directory verify missing file summary: %r" % text.stdout[:300])

    for args in (["--ai-json"], ["--ai-json", "--prove"]):
        p = subprocess.run([LYN, "verify", work] + args, capture_output=True,
                           text=True)
        if p.returncode != 0:
            problems.append("directory verify %s exit %d: %s" %
                            (" ".join(args), p.returncode,
                             (p.stderr or p.stdout)[:300]))
        try:
            doc = json.loads(p.stdout)
        except json.JSONDecodeError:
            problems.append("directory verify %s produced invalid JSON: %r" %
                            (" ".join(args), p.stdout[:300]))
            continue
        if not doc.get("ok") or doc.get("errors") != 0:
            problems.append("directory verify %s expected ok: %r" %
                            (" ".join(args), doc))
        if len(doc.get("files", [])) != 2 or not all(
                item.get("ok") for item in doc.get("files", [])):
            problems.append("directory verify %s did not cover both files" %
                            " ".join(args))

    with open(os.path.join(work, "bad.lyn"), "w", encoding="utf-8") as fh:
        fh.write("fn main() -> int { return missing }\n")
    bad = subprocess.run([LYN, "verify", work, "--ai-json"],
                         capture_output=True, text=True)
    if bad.returncode == 0:
        problems.append("directory verify accepted an invalid file")
    try:
        doc = json.loads(bad.stdout)
        if doc.get("ok") or doc.get("errors", 0) == 0:
            problems.append("directory verify failure JSON is not red: %r" % doc)
    except json.JSONDecodeError:
        problems.append("directory verify failure produced invalid JSON: %r" %
                        bad.stdout[:300])

    shutil.rmtree(work, ignore_errors=True)
    return problems


def release_features_regression():
    """Source mapping, C imports, static linking, and Windows C emission."""
    work = os.path.join(ROOT, ".build", "release-features")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    src = os.path.join(work, "main.lyn")
    with open(src, "w", encoding="utf-8") as fh:
        fh.write("import std.io\n@cimport(\"math.h\")\n\n"
                 "fn main() -> int {\n"
                 "    io.println(sqrt(81.0))\n"
                 "    return 0\n}\n")
    problems = []
    mapped = os.path.join(work, "mapped.c")
    p = subprocess.run([LYN, "build", src, "--emit-c", mapped],
                       capture_output=True, text=True)
    if p.returncode != 0:
        problems.append("mapped C emission failed: %s" % p.stderr[:300])
    else:
        text = open(mapped, encoding="utf-8").read()
        if "#line " not in text:
            problems.append("generated C has no #line source mapping")
        if "#include <math.h>" not in text:
            problems.append("generated C does not include a @cimport header")
    plain = os.path.join(work, "plain.c")
    p = subprocess.run([LYN, "build", src, "--emit-c", plain,
                        "--no-line-directives"], capture_output=True, text=True)
    if p.returncode != 0:
        problems.append("no-line-directives emission failed: %s" % p.stderr[:300])
    elif "#line " in open(plain, encoding="utf-8").read():
        problems.append("--no-line-directives still emitted #line")
    win = os.path.join(work, "win.c")
    p = subprocess.run([LYN, "build", src, "--target", "windows-x86_64",
                        "--emit-c", win], capture_output=True, text=True)
    if p.returncode != 0 or not os.path.isfile(win):
        problems.append("windows-x86_64 C emission failed: %s" % p.stderr[:300])
    static_bin = os.path.join(work, "static-app")
    p = subprocess.run([LYN, "build", src, "-o", static_bin, "--release",
                        "--static"], capture_output=True, text=True)
    if p.returncode != 0:
        problems.append("static build failed: %s" % p.stderr[:400])
    else:
        r = subprocess.run([static_bin], capture_output=True, text=True)
        if r.returncode != 0 or r.stdout.strip() != "9.0":
            problems.append("static binary output mismatch: %r" % r.stdout)
    return problems


def main():
    only = sys.argv[1] if len(sys.argv) > 1 else None
    files = sorted(f for f in os.listdir(TESTDIR) if f.endswith(".lyn"))
    if only:
        files = [f for f in files if only in f]
    passed = failed = 0
    for f in files:
        problems = run_case(os.path.join(TESTDIR, f))
        if problems:
            failed += 1
            print("FAIL %s" % f)
            for pr in problems:
                print("     - %s" % pr)
        else:
            passed += 1
            print("ok   %s" % f)
    directory_problems = verify_directory_regression()
    if directory_problems:
        failed += 1
        print("FAIL directory verification")
        for problem in directory_problems:
            print("     - %s" % problem)
    else:
        passed += 1
        print("ok   directory verification")
    feature_problems = release_features_regression()
    if feature_problems:
        failed += 1
        print("FAIL release features")
        for problem in feature_problems:
            print("     - %s" % problem)
    else:
        passed += 1
        print("ok   release features")
    print("\n%d passed, %d failed, %d total" % (passed, failed, passed + failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
