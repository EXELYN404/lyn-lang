<p align="center">
  <img src="assets/logo.svg" width="64" height="64" alt="Lyn interlocking ribbon L">
</p>

<p align="center">
  <img src="assets/banner.svg" alt="Lyn — Compiled Systems Language" width="100%">
</p>

<p align="center">
  <a href="https://github.com/Exelyn-Research/lyn-lang/releases/tag/v1.0.2"><img src="https://img.shields.io/badge/release-v1.0.2-0284C7?style=flat-square" alt="Release v1.0.2"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-0F172A?style=flat-square" alt="License Apache-2.0"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20x86__64-0F172A?style=flat-square" alt="Platform Linux x86_64">
  <img src="https://img.shields.io/badge/compiler-351%20KB-0F172A?style=flat-square" alt="Compiler 351 KB">
  <img src="https://img.shields.io/badge/tests-44%2F44%20%C2%B7%20ASan%2034%2F34-22C55E?style=flat-square" alt="Tests passing">
</p>

<p align="center">
  <a href="#quickstart">Quickstart</a> ·
  <a href="#contracts">Contracts</a> ·
  <a href="#ai-diagnostics">AI Diagnostics</a> ·
  <a href="#architecture">Architecture</a> ·
  <a href="#benchmarks">Benchmarks</a> ·
  <a href="#full-stack-example">Full-Stack Example</a>
</p>

Lyn is a compiled systems language for programs that need to be small, fast to build, and verifiable. The compiler emits C99, so the output is a native binary that links libc and nothing else; memory is managed by deterministic ARC, with no tracing collector and no lifetime syntax. Contracts are part of the type system: `requires`, `ensures`, `invariant`, and `old` are checked by the compiler and surfaced as structured JSON for editors, CI, and AI agents.

```
source (.lyn) → lexer → parser → type + contract verifier
              → ARC pass → C99 emitter → system cc → native binary
```

The compiler is a single C11 executable. There is no LLVM dependency, no package manager in the build path, and no runtime VM. A release build of a small service is one `cc` invocation.

---

## Quickstart

### Install

On Linux x86_64, install with one command:

```sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.0.2/install.sh | sh
```

The script detects whether it is running from a checkout, an extracted release tarball, or a pipe. With no local files it downloads the latest release, installs `lyn` plus `runtime/`, `std/`, and `SPEC.md`, then runs `lyn doctor`. On macOS and non-x86_64 hosts it builds from source with the system C compiler.

From a checkout:

```sh
git clone https://github.com/Exelyn-Research/lyn-lang.git
cd lyn-lang
./install.sh
lyn doctor
```

Pin a release or choose a prefix:

```sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.0.2/install.sh | LYN_VERSION=v1.0.2 sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.0.2/install.sh | LYN_PREFIX="$HOME/.local" sh
```

`install.sh` installs the compiler to `/usr/local/bin/lyn` when run as root, or `~/.local/bin/lyn` otherwise. It places `runtime/`, `std/`, and `SPEC.md` under the matching `share/lyn` prefix. The only host dependency for compiling Lyn programs is a C11 compiler: `cc`, `gcc`, or `clang`.

### Create a project

```sh
lyn init hello
cd hello
lyn run src/main.lyn
```

`lyn init` writes `lyn.toml`, `src/main.lyn`, `src/util.lyn`, and an `AGENTS.md` guide for coding agents. The generated project is already split across modules.

### Editor and terminal support

`install.sh` also installs Lyn syntax files for GNU nano, Vim/Neovim, Sublime
Text/bat, and VS Code, registers the `text/x-lyn` MIME type, and installs the
official `assets/logo.svg` as the `.lyn` file icon. Optional editors and desktop
utilities are skipped when they are not present; the compiler installation never
fails because of them.

| Editor | Installed support |
| --- | --- |
| GNU nano | `lyn.nanorc`, included from `~/.nanorc` when nano is available |
| Vim / Neovim | syntax and filetype detection under `~/.vim` and `~/.config/nvim` |
| Sublime Text / bat | `Lyn.sublime-syntax`; `bat cache --build` runs when bat exists |
| VS Code | `editors/vscode` language extension with grammar and file icon theme |
| Desktop | `text/x-lyn` MIME XML and `text-x-lyn.svg` icon |

GitHub renders `.lyn` files with the repository's `.gitattributes` language
mapping. The syntax definitions cover contracts (`requires`, `ensures`,
`invariant`, `old`, `result`), ARC-managed types, strings with interpolation,
raw strings, and the standard `std.*` modules.

### Check the installation

```sh
lyn doctor
```

```text
lyn doctor — 1.0.2
  LYN_HOME         : /home/you/.local/share/lyn (LYN_HOME)
  runtime          : /home/you/.local/share/lyn/runtime
  std              : /home/you/.local/share/lyn/std
  C compiler       : /usr/bin/cc
  compiler version : cc (Debian 14.2.0-19) 14.2.0
  AddressSanitizer : supported
  status           : ready
```

Runtime and stdlib resolution is global: `LYN_HOME` first, then `../share/lyn` relative to the `lyn` executable, then `/usr/local/share/lyn`.

---

## Contracts

Contracts are written next to the function or struct they protect. They are not comments and they are not a separate specification file.

```lyn
import std.io

struct Account {
    owner: str
    credits: int = 0
    invariant credits >= 0
}

fn charge(balance: int, amount: int) -> Result<int>
    requires amount > 0
    requires balance >= amount
    ensures result >= 0
    ensures result == old(balance) - amount
{
    return ok(balance - amount)
}

fn main() -> int {
    let mut account = Account { owner: "ada", credits: 100 }

    match charge(account.credits, 30) {
        ok(left) => {
            account.credits = left
            io.println("remaining {account.credits}")
        }
        err(e) => io.println("rejected: {e}")
    }
    return 0
}
```

- `requires` is a caller obligation. The verifier checks it where the call is visible.
- `ensures` is a callee obligation. `result` names the return value; `old(x)` snapshots a parameter at entry.
- `invariant` belongs to a struct and is checked on construction and field assignment.
- Violations produce a diagnostic before code generation, or a runtime trap with exit code `3` when the value is only known at run time.

Run the verifier directly:

```sh
lyn verify src/main.lyn
lyn verify src/main.lyn --ai-json
```

---

## AI Diagnostics

`--ai-json` returns a stable, machine-readable diagnostic object. The same format is used by `lyn verify`, `lyn build`, and runtime contract failures when `LYN_AI_JSON=1` is set.

```sh
$ lyn verify src/transfer.lyn --ai-json
```

```json
{
  "ok": false,
  "diagnostics": [
    {
      "code": "E2003",
      "kind": "contract_call_violation",
      "message": "precondition of `transfer` may be violated: requires amount > 0, got amount = -5",
      "hint": "pass amount > 0 or relax the precondition",
      "line": 18,
      "col": 5
    }
  ]
}
```

Every diagnostic carries a stable code (`E1xxx` syntax, `E2xxx` contracts, `E3xxx` types), a source location, and a hint. An agent can read the object, change one call site, and re-run the verifier without parsing compiler prose.

`lyn doc --ai` prints a compact language and stdlib reference for that same loop:

```sh
lyn doc --ai
```

---

## Zero-Dependency HTTP

`std.net.http` is built into the compiler and runtime. A complete JSON service is one file and one binary.

```lyn
import std.json
import std.net.http

fn health(req: HttpRequest) -> HttpResponse {
    let body = json.object()
    json.set_bool(body, "ok", true)
    json.set_str(body, "service", "lyn")
    return http.json(200, json.encode(body))
}

fn main() -> int {
    let srv = http.server()

    // Token bucket per client IP. Rejected requests get 429 + Retry-After: 1.
    srv.rate_limit("/api", 120, 60)
    srv.get("/api/health", health)

    let greeting = "pong"
    srv.get("/api/ping", |req: HttpRequest| http.text(200, greeting))

    http.serve(srv, 8080)?
    return 0
}
```

```sh
lyn build src/main.lyn -o api --release
./api
curl -s http://127.0.0.1:8080/api/health
```

The HTTP layer includes keep-alive, a worker pool, path parameters, SSE, static mounts, and per-IP rate limits. Handlers can be named functions or lambdas that capture local state by value; captured values are retained and released by ARC.

---

## Benchmarks

<p align="center">
  <img src="assets/metrics.svg" alt="Lyn measured profile: 120 ms compile, 26 MB peak RSS, 99 KB CLI binary, 25,290 req/s at 0.447 ms p99" width="100%">
</p>

Measured on the release build with `cc -O2` on an x86_64 Linux host. The benchmark source is in `benchmarks/` and can be reproduced with `./benchmarks/run_benchmarks.sh`.

| Measured on this host | Compile ms | Peak RSS MB | Binary KB | fib(32) ms | HTTP req/s | p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **Lyn** | **120** | **26** | **99** | **9** | **25,290** | **0.447** |
| C (gcc -O2) | 61 | 26 | 16 | 4 | 37,338 | 1.539 |
| C++ (g++ -O2) | 76 | 28 | 16 | 4 | 37,642 | 1.646 |

### Six-language comparison

Only Lyn, C and C++ were installed on the benchmark host. The other rows are
architectural/ecosystem baselines, not measurements from this machine; the
script prints `n/a` for them instead of inventing numbers.

| Language | Toolchain / backend | Measured compile ms | Measured binary KB | Contracts | Practical trade-off |
| --- | --- | ---: | ---: | --- | --- |
| **Lyn** | 351 KB compiler → C99 → system `cc` | **120** | **99** | `requires` / `ensures` / `invariant` / `old`; Z3 `--prove` | Millisecond builds, AI-readable diagnostics, small native SaaS binaries |
| **Rust** | rustc + LLVM; >500 MB toolchain | n/a (absent) | 300–2,000 typical | external crates / macros | Zero-cost abstractions and industry-standard memory safety, at the cost of lifetimes and slower builds |
| **Go** | SSA → native; GC runtime | n/a (absent) | 2,000–8,000 static | none | Fast builds and a huge ecosystem, with GC pauses and a larger deployment unit |
| **C++20** | GCC/LLVM; heavy templates | **76** | **16** | none until C++26 | Maximum raw control, but memory safety depends on strict discipline |
| **Zig** | LLVM / self-hosted; `comptime` | n/a (absent) | 100–1,000 typical | none | Explicit allocators and excellent C interop, with no automatic ARC or contract verifier |
| **Anthropic Rattle** | AnTT dependent types → x86 | n/a (research) | research artifact | Dependent-type proofs | Strong formal-verification research, not yet packaged for general SaaS engineering |

| Lyn product profile | Result |
| --- | ---: |
| SaaS build, full example | **0.55 s** |
| SaaS binary, SPA + contracts | **183 KB** |
| Concurrency suite, 100 connections | **~5.6k req/s, p99 ~22 ms, 0 failures** |
| Compiler binary, `-O2 -s` | **351 KB** |

The numbers describe a specific machine and workload. They are useful for tracking regressions and for sizing a build step, not for ranking languages in the abstract.

---

## Architecture

Lyn, Rust, Go, Zig, C++20, and Anthropic Rattle solve different parts of the systems problem. The matrix below compares design choices, not benchmark scores.

| | **Lyn** | **Rust** | **Go** | **Zig** | **C++20** | **Anthropic Rattle** |
| --- | --- | --- | --- | --- | --- | --- |
| **Memory management** | Deterministic ARC + scope destructors; no GC, no lifetime annotations | Ownership + borrow checker; compile-time lifetimes; deterministic drops | Concurrent tracing GC; escape analysis | Manual allocation; explicit allocators; `defer` | Manual / RAII; deterministic destruction | Proof-oriented runtime; dependent-type research |
| **Compilation pipeline** | Lexer → parser → type + contract verifier → ARC pass → C99 → system `cc` | HIR → MIR → LLVM; monomorphization | SSA → native backend; fast package compilation | LLVM or self-hosted backend; `comptime` | Templates → LLVM / GCC / MSVC; heavy header model | AnTT dependent types → x86; research pipeline |
| **Built-in contracts** | `requires` / `ensures` / `invariant` / `old`; static checks plus runtime guards | None in the language; external crates and macros | None in the language | None in the language | None until C++26 contracts | Dependent types and formal proof obligations |
| **Machine diagnostics** | `--ai-json` with code, kind, message, line, col, hint | `cargo --message-format=json`; rustc text output | Compiler text; `go vet -json` | Compiler text; verbose build output | Compiler text; clang `-fdiagnostics-format=json` | Type errors and proof obligations |
| **Binary footprint** | 95 KB minimal CLI; 183 KB full SaaS | 300 KB to several MB depending on std and allocator | 2–8 MB static; runtime included | Small; libc and allocator dependent | 16 KB minimal plus libc/libstdc++ | Research artifact; no production packaging |

Lyn targets a narrower point in that space: a small compiler, millisecond builds, contracts that application code can actually use, and a single native binary for services and tooling. It does not attempt Rust's zero-cost generic model, Go's ecosystem, Zig's comptime, or C++'s raw control.

---

<details>
<summary><strong>CLI reference</strong></summary>

<br>

| Command | Purpose |
| --- | --- |
| `lyn init <project>` | Scaffold `lyn.toml`, `src/main.lyn`, `src/util.lyn`, `AGENTS.md` |
| `lyn run <file>` | Compile and execute in one step |
| `lyn build <file> -o <out> [--release] [--asan]` | Emit a native binary; keep the generated C with `LYN_KEEP_C=1` |
| `lyn verify <file> [--ai-json] [--prove]` | Parse, type-check, and optionally prove contracts with Z3 |
| `lyn fmt <file>` | Deterministic formatter; `--check` for CI |
| `lyn doc [--ai]` | Print the language, contract, and stdlib reference |
| `lyn doctor` | Report version, `LYN_HOME`, C compiler, ASan support, readiness |
| `lyn add <url>[@tag]` | Install a Git dependency into the content-addressed cache |
| `lyn fetch` | Restore dependencies recorded in `lyn.lock` |

</details>

<details>
<summary><strong>Standard library</strong></summary>

<br>

`std.*` modules are built into the compiler and runtime. Importing them does not read files from disk; the `std/` directory is an offline reference for editors and agents.

| Module | Import | Surface |
| --- | --- | --- |
| io | `import std.io` | Printing, stdin, args, environment, process exit |
| fs | `import std.fs` | File and directory operations |
| json | `import std.json` | JSON values, parsing, encoding, typed setters |
| crypto | `import std.crypto` | SHA-256, HMAC, random tokens |
| db.sqlite | `import std.db.sqlite` | Embedded JSON document store with WAL replay |
| net.http | `import std.net.http` | HTTP server, routing, SSE, static mounts, rate limits |
| ai | `import std.ai` | Tool schemas, argument validation, JSON repair |

Run `lyn doc --ai` for exact signatures.

</details>

<details>
<summary><strong>Modules, closures, and rate limits</strong></summary>

<br>

`import util` loads `util.lyn` beside the importing file. The loader also checks `src/util.lyn` and dotted paths such as `import app.util`. Declarations merge into one namespace, diamond imports are deduplicated, and duplicate symbols are rejected before C99 is emitted. Package imports are additionally namespaced by cache path, so two dependencies can expose the same function or type name without colliding in generated C99.

Lambdas capture outer locals by value. ARC retains the captured values when the closure is created and releases them when the environment is dropped. They work with `filter`, `map`, `reduce`, `for_each`, `any`, `all`, `sort_by`, and HTTP route handlers.

```lyn
import std.net.http

fn main() -> int {
    let bonus = 7
    let adjusted = map([1, 2, 3], |x: int| x + bonus)
    let srv = http.server()
    let greeting = "pong"
    srv.get("/ping", |req: HttpRequest| http.text(200, greeting))
    return 0
}
```

`srv.rate_limit(prefix, max_requests, window_sec)` installs a thread-safe token bucket per client IP. Rejected requests receive HTTP 429 with `Retry-After: 1`.

</details>

---

## Full-Stack Example

<a id="full-stack-example"></a>

`examples/exelyn_agent_cloud` is a complete AI-agent SaaS written in Lyn: authentication, credit accounting, API keys, agent CRUD, verification logs, SSE streaming, and an embedded Dark Liquid Glass SPA. The server, data layer, contracts, and frontend compile into one binary.

<p align="center">
  <img src="examples/exelyn_agent_cloud/docs/landing.png" alt="Exelyn Agent Cloud landing page" width="100%">
</p>

| Layer | Implementation |
| --- | --- |
| HTTP server | `std.net.http` — worker pool, routing, path params, SSE, keep-alive |
| Persistence | `std.db.sqlite` — WAL log with in-memory index, replayed on start-up |
| Auth | SHA-256 password hashing, bearer session tokens |
| Billing | Contract-verified credit ledger, five credits per verified run |
| API keys | `lyn_sk_` tokens with quota guarded by a struct invariant |
| Frontend | Dark Liquid Glass SPA embedded in the binary at `/` and `/app` |
| Rate limiting | `/api/playground` protected by `server.rate_limit` |

```sh
lyn build examples/exelyn_agent_cloud/src/main.lyn \
  -o dist/exelyn-agent-cloud --release
./dist/exelyn-agent-cloud          # http://localhost:8080
```

```sh
python3 examples/exelyn_agent_cloud/tests/e2e.py http://127.0.0.1:8080
python3 examples/exelyn_agent_cloud/tests/load.py http://127.0.0.1:8080 100
```

The example is 1,732 lines of Lyn. The release binary is 183 KB and links only libc. The E2E suite walks signup → login → agent CRUD → key issue → contract-verified run → credit ledger → stats/logs → playground → SSE → cross-account isolation → teardown.

---

## Verification

```sh
python3 tests/run_tests.py                       # language + contract suite
python3 tests/run_asan.py                        # same suite with AddressSanitizer
python3 tests/compiler_regressions_test.py       # generated-C loop identifier regression
python3 tests/http/load_test.py                  # 2,000 requests, 100 connections
python3 tests/http/rate_limit_test.py            # burst -> 200, overflow -> 429
python3 tests/http/keep_alive_test.py            # reused HTTP/1.1 + HTTP/1.0 close
python3 tests/editor_syntax_test.py              # editor syntax, MIME, installer assets
python3 examples/exelyn_agent_cloud/tests/e2e.py http://127.0.0.1:8080
./benchmarks/run_benchmarks.sh                   # empirical benchmark table
```

v1.0.1 fixes three production issues found by an external Lyn service: nested
loops no longer emit a C identifier that can collide with system headers, return
values are evaluated before ARC scope cleanup (including `Result` method calls),
and HTTP/1.0 connections close cleanly while HTTP/1.1 keep-alive remains reusable.

Current results:

| Suite | Result |
| --- | ---: |
| Language + contracts | 47 / 47 |
| AddressSanitizer | 37 / 37, zero leaks |
| HTTP concurrency | 2,000 requests, 0 failures |
| HTTP keep-alive | 5 reused HTTP/1.1 requests; HTTP/1.0 closes |
| Rate limiter | Burst of 3 → 200, overflow → 429 |
| Editor + installer assets | nano, Vim, Neovim, Sublime/bat, VS Code, MIME, icon |
| Exelyn Agent Cloud E2E | 47 / 47 |

### Enterprise hardening audits

The v1.0 hardening pass adds adversarial compiler, HTTP, WAL, portability, and
soak audits. Each one is reproducible from a clean checkout and writes a JSON
result next to its script.

| Audit | Command | Result |
| --- | --- | --- |
| Compiler fuzz | `python3 tests/enterprise/fuzz_test.py` | **615 compiler fuzz inputs**, 0 crashes/hangs, 585 structured diagnostics |
| Strict C99 + ASan | `python3 tests/enterprise/strict_compiler_test.py` | **Strict `-Werror -pedantic` C99 compliance** for the compiler, 9 runtime objects and 2 generated programs; ASan+UBSan clean |
| HTTP/JSON fuzz | `python3 tests/enterprise/http_json_fuzz_test.py` | 201 malformed/valid requests, 0 failures |
| WAL crash recovery | `python3 tests/enterprise/db_crash_recovery_test.py` | **8/8 WAL crash-recovery scenarios**, including SIGKILL, recover a valid prefix |
| Endurance soak | `python3 tests/enterprise/endurance_test.py --seconds 20 --threads 8` | **147,950-request soak test at 2 MB flat RSS**; 7,397 req/s, p99 2.687 ms, 0 errors |

Measured on this host with GCC 14.2.0:

| Enterprise metric | Result |
| --- | ---: |
| Compiler fuzz cases | 615 |
| Compiler fuzz max verify / build | 10.27 ms / 59.89 ms |
| Strict generated C, full SaaS | 203,513 bytes |
| HTTP fuzz p99 / max | 0.658 ms / 4.635 ms |
| Rate limiter burst / overflow | 30 × 200 / 50 × 429 |
| WAL max reopen | 125.7 ms |
| Soak throughput / p99 | 7,397.5 req/s / 2.687 ms |
| Soak RSS start / end | 2,088 / 2,088 KB |
| Soak request errors | 0 |

The hardening pass also fixed issues these audits exposed: HTTP pipelining now
preserves leftover bytes per connection, oversized headers are rejected even
when they arrive in one read, `db.close` no longer double-releases, runtime
error/option constructors no longer leak temporaries, and the embedded runtime
is emitted as byte arrays so the compiler itself builds under
`-Werror=overlength-strings`.

Full audit notes and result files are in
[`tests/enterprise/`](tests/enterprise/).

---

## Project Layout

```
compiler/   C11 compiler: lexer, parser, verifier, ARC pass, C99 emitter, CLI
runtime/    ARC strings/lists/maps, JSON, SHA-256, WAL store, HTTP server
std/        Lyn-level std module surface and offline reference
tests/      Contract, memory-safety, and concurrency suites
examples/   exelyn_agent_cloud — full-stack AI agent SaaS in Lyn
assets/     Logo, banner, and metrics SVGs
SPEC.md     Language specification
```

The language specification is in [SPEC.md](SPEC.md). The compiler is C11; the generated code is C99. `lyn doctor` is the fastest way to check a new host.

---

## License

Apache-2.0 © 2026 **Exelyn-Research**

Lyn is developed by Exelyn-Research. The compiler, runtime, standard library reference, and examples are released under the Apache License 2.0. See [LICENSE](LICENSE).

`#SystemsProgramming` `#CompilerDesign` `#DesignByContract` `#FormalVerification` `#AIAgents` `#OpenSource` `#ExelynResearch`
