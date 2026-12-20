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

No LLVM. No Rust toolchain. No GC. A ~303 KB C11 compiler that emits C99 and
lets `cc` finish the job.

## How Lyn compares

| | **Lyn** | **Rust** | **Go** | **C++20** | **Zig** | **Anthropic Rattle** |
| --- | --- | --- | --- | --- | --- | --- |
| Backend | C99 + ARC | LLVM | native + GC | LLVM/GCC | LLVM/self-hosted | research (AnTT → x86) |
| Memory model | ARC + scope destructors | borrow checker, `'a` lifetimes | tracing GC | manual / RAII | manual allocators, `comptime` | dependent types |
| Contracts in-language | `requires` / `ensures` / `invariant` / `old` | no (external crates) | no | no (C++26 contracts pending) | no | yes, proof-oriented |
| Compiler / toolchain | ~303 KB + system `cc` | > 500 MB rustup + cargo | ~200–400 MB SDK | 100s MB GCC/Clang | ~50–100 MB | research preview |
| Compile model | milliseconds, one C99 unit | seconds, LLVM | fast | seconds, templates | fast | research |
| AI-readable diagnostics | `--ai-json` native | `cargo --message-format=json` | plain text | plain text | plain text | research |
| Learning curve | small | steep (`'a`, traits, `Send`/`Sync`) | small | very steep | moderate/steep | research |
| Production packaging | single binary, `install.sh`, Docker | mature | mature | mature | growing | not packaged for general SaaS |
| Best fit | contract-checked AI agents, SaaS, tooling | systems, zero-cost abstractions | services, CLIs | maximum control, legacy | C interop, embedded | formal-methods research |

Lyn does not try to beat Rust on raw systems control or Go on ecosystem size. It
targets the gap those languages leave for **AI-written application code**: a
small compiler, contracts the model can read back, millisecond builds, and a
single binary that runs anywhere a C compiler exists.

## Measured on this machine

Run `./benchmarks/run_benchmarks.sh` to reproduce. The workload is recursive
`fib(32)` in a release build (median of 3 runs), plus a minimal keep-alive HTTP
handler measured with 5,000 requests over 50 connections. Rust, Go, Zig and
Rattle are **not installed in this environment**, so they are not presented as
measured numbers; their entries below are architectural/ecosystem baselines.

| Language | Compile ms | Peak compile RSS | Binary KB | `fib(32)` ms | HTTP req/s | HTTP p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **Lyn** | 77 | 27 MB | 87 | 4 | 16,677 | 1.03 |
| C (gcc -O2) | 64 | 26 MB | 16 | 4 | 21,978 | 2.83 |
| C++ (g++ -O2) | 75 | 28 MB | 16 | 4 | 21,711 | 2.55 |
| Rust | not installed | ~500 MB+ toolchain | ~300–500 typical | baseline: LLVM `-O2` | baseline: actix/warp 10k–100k+ | baseline: framework dependent |
| Go | not installed | ~200–400 MB SDK | ~2–8 MB static | baseline: GC runtime | baseline: net/http 10k–100k+ | baseline: GC pauses |
| Zig | not installed | ~50–100 MB | small | baseline: LLVM `-O2` | baseline: std.http / zap | baseline: manual arenas |
| Anthropic Rattle | not installed | research preview | n/a | n/a | n/a | research; not production-packaged |

The **SaaS workload** is the real proof: `examples/exelyn_agent_cloud` (auth,
credits, keys, agents, SSE, embedded SPA) builds with `--release` in **~0.50 s**
and produces a **~171 KB** standalone binary. The concurrency suite sustains
**~6k req/s** at **p99 ~20 ms** with 100 in-flight connections and zero
failures.

## Install

```sh
./install.sh
```

The installer builds `lyn` with `-O2 -s`, then installs:

- `/usr/local/bin/lyn` when run as root, otherwise `~/.local/bin/lyn`
- `runtime/`, `std/` and `SPEC.md` to `/usr/local/share/lyn` or
  `~/.local/share/lyn`

Override the prefix with `LYN_PREFIX=/opt/lyn ./install.sh`. Resolution order
for runtime and stdlib is `LYN_HOME`, then `../share/lyn` relative to the
executable, then `/usr/local/share/lyn`.

```sh
lyn doctor       # version, LYN_HOME, cc, ASan, readiness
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
lyn init my-app                  # scaffold lyn.toml, src/main.lyn, src/util.lyn, AGENTS.md
lyn run src/main.lyn             # compile & run
lyn build src/main.lyn -o app --release
lyn verify src/main.lyn --ai-json
lyn fmt src/main.lyn             # deterministic formatter
lyn doc --ai                     # token-efficient syntax/contract/std reference
lyn doctor                       # LYN_HOME, cc, ASan and readiness checks
```

## Closures, modules and rate limits

Lambdas capture outer locals by value with ARC retain/release. They work with
`filter`/`map`/`reduce`/`for_each`/`any`/`all`/`sort_by` and as HTTP route
handlers:

```lyn
let bonus = 7
let adjusted = map([1, 2, 3], |x: int| x + bonus)

let greeting = "pong"
srv.get("/ping", |req: HttpRequest| http.text(200, greeting))
```

`import util` loads `util.lyn` beside the importing file (also `src/util.lyn`
and dotted paths such as `import app.util`). Declarations merge into one
namespace, the loader deduplicates diamond imports, and duplicate symbols are
rejected before C99 is emitted.

`srv.rate_limit(prefix, max_requests, window_sec)` installs a thread-safe
token bucket per client IP. Rejected requests get HTTP 429 with
`Retry-After: 1`. The SaaS example applies it to `/api/playground`.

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
python3 tests/run_tests.py        # language + contract suite (42)
python3 tests/run_asan.py         # same suite with -fsanitize=address (32)
python3 tests/http/load_test.py   # 2,000 requests, 100 concurrent connections
python3 tests/http/rate_limit_test.py  # burst -> 200, overflow -> 429
python3 examples/exelyn_agent_cloud/tests/e2e.py http://127.0.0.1:8080
python3 examples/exelyn_agent_cloud/tests/load.py http://127.0.0.1:8080 100
./benchmarks/run_benchmarks.sh    # empirical multi-language table
```

Measured on this machine (release build, `cc -O2`):

| Metric | Value |
| --- | --- |
| Compiler binary | 303 KB |
| `lyn build` SaaS example | 0.50 s |
| Output binary (SaaS, embedded SPA + contracts) | 171 KB |
| Minimal HTTP handler | 16.7k req/s, p99 1.03 ms |
| Concurrency suite (100 connections) | ~6k req/s, p99 ~20 ms, 0 errors / 2000 req |
| ASan suite | 32/32, zero leaks |
| SaaS E2E | 47/47 checks, 0 failures |

## License

Apache-2.0 © 2026 EXELYN RESEARCH
