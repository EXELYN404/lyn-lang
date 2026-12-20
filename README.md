# Lyn

**Ultra-lightweight, contract-verified compiled programming language for autonomous AI agents.**

by **EXELYN RESEARCH** · `.lyn` · `lyn`

Lyn is a statically typed language that compiles to native standalone binaries in
milliseconds. It exists because AI agents now write most of the code, and no
human reviews every line. Lyn answers that with **design-by-contract built into
the language** — `requires`, `ensures`, `invariant` — verified statically where
possible, proven at runtime everywhere else, and reported as machine-readable
JSON so an agent can heal its own code.

```
Source (.lyn) → Lexer → Parser (AST) → Type & Contract Verifier
              → ARC Pass → C99 Emitter → cc → Native binary
```

No LLVM. No Rust toolchain. No GC. A ~200 KB C11 compiler that emits C99 and
lets `cc` finish the job.

## Why it is different

| | Lyn | Rust | Rattle |
| --- | --- | --- | --- |
| Contracts in the language | `requires` / `ensures` / `invariant` | no (external crates) | yes |
| Compiler size | ~200 KB | ~400 MB toolchain | research prototype |
| Compile a 1 kloc program | milliseconds | seconds | n/a |
| AI-readable diagnostics | `--ai-json` native | `--message-format=json` | partial |
| Memory model | ARC + scope destructors | borrow checker + lifetimes | n/a |
| Lifetime annotations | never | mandatory | n/a |

## Install

```sh
make            # builds ./lyn (C11, no dependencies)
sudo make install   # /usr/local/bin/lyn
```

Requires a C11 compiler (`cc`/`gcc`/`clang`). That is the entire dependency list.

## 60-second tour

```lyn
import std.io
import std.crypto

struct ApiKey {
    id: str
    quota: int = 1000
    invariant quota >= 0
}

fn transfer_credits(balance: int, amount: int) -> Result<int>
    requires amount > 0
    requires balance >= amount
    ensures result >= 0
{
    return ok(balance - amount)
}

fn main() -> int {
    let mut key = ApiKey { id: "k_live_9f2" }
    key.quota = key.quota - 250
    io.println("key {key.id} quota {key.quota} hash {crypto.sha256(key.id)}")

    match transfer_credits(100, 30) {
        ok(v)  => io.println("remaining {v}")
        err(e) => io.println("failed: {e}")
    }
    return 0
}
```

```sh
lyn run tour.lyn
lyn verify tour.lyn --ai-json
```

A deliberate contract violation is caught before your code ever ships:

```sh
$ lyn verify bad.lyn --ai-json
{ "ok": false, "diagnostics": [ {
    "code": "E2003", "kind": "contract_call_violation",
    "message": "precondition of `transfer_credits` may be violated: requires amount > 0, got amount = -5",
    "hint": "pass amount > 0 or relax the precondition" } ] }
```

## CLI

```sh
lyn init my-app                  # scaffold lyn.toml + src/main.lyn
lyn run src/main.lyn             # compile & run
lyn build src/main.lyn -o app --release
lyn verify src/main.lyn --ai-json
lyn fmt src/main.lyn             # deterministic formatter
```

## Layout

```
compiler/   C11 compiler: lexer, parser, verifier, ARC pass, C99 emitter, CLI
runtime/    lyn_runtime.{h,c}: ARC strings/lists/maps, JSON, SHA-256, WAL store, HTTP
std/        Lyn-level std module surface (documentation + typed stubs)
tests/      contract, memory-safety (ASan) and concurrency test suites
examples/   exelyn_agent_cloud — full-stack AI agent SaaS written 100% in Lyn
SPEC.md     the language specification
```

## The proof

`examples/exelyn_agent_cloud` is a complete Dark Liquid Glass AI-agent SaaS —
auth, credits, API keys, agents, verification logs, SSE streaming, embedded SPA —
served from **one 100% Lyn binary**, with contracts on every business rule.

```sh
lyn build examples/exelyn_agent_cloud/src/main.lyn -o dist/exelyn-agent-cloud --release
./dist/exelyn-agent-cloud            # http://localhost:8080
python3 examples/exelyn_agent_cloud/tests/e2e.py  http://127.0.0.1:8080
python3 examples/exelyn_agent_cloud/tests/load.py http://127.0.0.1:8080 100
```

## Verification

```sh
python3 tests/run_tests.py        # language + contract suite
python3 tests/run_asan.py         # same suite built with -fsanitize=address
python3 tests/http/load_test.py   # concurrent HTTP server load
python3 tests/bench.py            # compiler size, build time, binary size
```

Measured on this machine (release build, `cc -O2`):

| Metric | Value |
| --- | --- |
| Compiler binary | 285 KB |
| `lyn build` (warm cache) | 65 ms |
| Output binary (JSON + contracts) | 83 KB |
| HTTP server throughput | ~6.5k req/s, p99 19.6 ms, 0 errors / 2000 req |
| SaaS under 100 concurrent users | 500 agent runs, 0 failures, 0 leaks |

## License

Apache-2.0 © 2026 EXELYN RESEARCH
