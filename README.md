<p align="center">
  <img src="assets/banner.svg" alt="Lyn — Compiled Systems Language with native contracts" width="100%">
</p>

<p align="center">
  <a href="https://github.com/Exelyn-Research/lyn-lang/releases/tag/v1.3.0"><img src="https://img.shields.io/badge/release-v1.3.0-0284C7?style=flat-square" alt="Release v1.3.0"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-0F172A?style=flat-square" alt="License Apache-2.0"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20x86__64%20%7C%20ARM64%20%7C%20macOS%20arm64%20%7C%20x86__64-0F172A?style=flat-square" alt="Platform Linux x86_64 and ARM64, macOS arm64 and x86_64">
  <img src="https://img.shields.io/badge/compiler-459%20KB-0F172A?style=flat-square" alt="Compiler 459 KB">
  <img src="https://img.shields.io/badge/tests-58%2F58%20%C2%B7%20ASan%2048%2F48-22C55E?style=flat-square" alt="Tests passing">
</p>

<p align="center">
  <a href="#quickstart">Quickstart</a> ·
  <a href="#ecosystem">Ecosystem</a> ·
  <a href="#update-lyn">Update</a> ·
  <a href="#contracts">Contracts</a> ·
  <a href="docs/contract-card.md">Contract Card</a> ·
  <a href="#proving">Proving</a> ·
  <a href="#packages">Packages</a> ·
  <a href="#diagnostics">Diagnostics</a> ·
  <a href="#profile">Profile</a> ·
  <a href="#full-stack-example">Full-Stack Example</a> ·
  <a href="#ffi-wasm">C FFI & WebAssembly</a>
</p>

Lyn is a compiled systems language for programs that need to be small, fast to build, and verifiable. The compiler emits C99, so the output is a native binary that links libc and nothing else; memory is managed by deterministic ARC, with no tracing collector and no lifetime syntax. Contracts are part of the type system: `requires`, `ensures`, `invariant`, and `old` are checked by the compiler and surfaced as structured JSON for editors, CI, and automated review.

```
source (.lyn) → lexer → parser → type + contract verifier
              → ARC pass → C99 emitter → system cc → native binary
```

The compiler is a single C11 executable. There is no LLVM dependency and no runtime VM. Dependencies are optional content-addressed Git checkouts; a release build of a small service is still one `cc` invocation.

---

## Quickstart

### Install

Install with one command on Linux x86_64, Linux ARM64, macOS Apple Silicon, or macOS Intel:

```sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.3.0/install.sh | sh
```

The script detects whether it is running from a checkout, an extracted release tarball, or a pipe. With no local files it selects the native prebuilt archive, verifies its `.sha256` with `sha256sum` on Linux or `shasum -a 256` on macOS, installs `lyn` plus `runtime/`, `std/`, `SPEC.md`, and editor support, then runs `lyn doctor`. Unsupported hosts and unavailable archives fall back to a local C11 build.

From a checkout:

```sh
git clone https://github.com/Exelyn-Research/lyn-lang.git
cd lyn-lang
./install.sh
lyn doctor
```

Pin a release or choose a prefix:

```sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.3.0/install.sh | LYN_VERSION=v1.3.0 sh
curl -fsSL https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/refs/tags/v1.3.0/install.sh | LYN_PREFIX="$HOME/.local" sh
```

`install.sh` installs the compiler to `/usr/local/bin/lyn` when run as root, or `~/.local/bin/lyn` otherwise. It places `runtime/`, `std/`, and `SPEC.md` under the matching `share/lyn` prefix. The only host dependency for compiling Lyn programs is a C11 compiler: `cc`, `gcc`, or `clang`.

### Create a project

```sh
lyn init hello
cd hello
lyn run src/main.lyn
```

`lyn init` writes `lyn.toml`, `src/main.lyn`, `src/util.lyn`, and an `AGENTS.md` guide for coding assistants. The generated project is already split across modules.

### Docker sandbox

A minimal Alpine image ships `gcc`, the Lyn compiler, the runtime, and `std`:

```sh
docker build -t lyn-sandbox .
docker run --rm -it -v "$PWD:/workspace" lyn-sandbox
```

The image runs `lyn doctor` at build time and as a healthcheck, starts a shell
by default, presets `LYN_HOME=/usr/local/share/lyn`, and needs no network access
for native builds.

### Editor and terminal support

`install.sh` also installs Lyn syntax files for GNU nano, Vim/Neovim, Sublime
Text/bat, and VS Code, registers the `text/x-lyn` MIME type, and installs the
official `assets/logo.svg` as the `.lyn` file icon. Optional editors and desktop
utilities are skipped when they are not present; the compiler installation never
fails because of them.

Download `lyn-lang-1.3.0.vsix` from the [v1.3.0 release](https://github.com/Exelyn-Research/lyn-lang/releases/download/v1.3.0/lyn-lang-1.3.0.vsix) and install it from the download directory:

```sh
code --install-extension lyn-lang-1.3.0.vsix
```

For Tree-sitter editors, use the standalone grammar at
[Exelyn-Research/tree-sitter-lyn](https://github.com/Exelyn-Research/tree-sitter-lyn).
It ships the generated parser, `queries/highlights.scm`, and `queries/locals.scm`.

- **Neovim:** add the repository to `nvim-treesitter` as the `lyn` parser using `src/parser.c`, then register `lyn` for the `lyn` filetype (`source.lyn`).
- **Zed:** load the grammar through a Zed language extension; point its Tree-sitter configuration at this repository and reuse `queries/highlights.scm` and `queries/locals.scm`.

The grammar covers the same contracts, ARC-managed types, interpolation, raw strings, and `std.*` modules as the built-in syntax files.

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
lyn doctor — 1.3.0
  LYN_HOME         : /home/you/.local/share/lyn (LYN_HOME)
  runtime          : /home/you/.local/share/lyn/runtime
  std              : /home/you/.local/share/lyn/std
  C compiler       : /usr/bin/cc
  compiler version : cc (Debian 14.2.0-19) 14.2.0
  AddressSanitizer : supported
  status           : ready
```

Runtime and stdlib resolution is global: `LYN_HOME` first, then `../share/lyn` relative to the `lyn` executable, then `/usr/local/share/lyn`.

### Update Lyn

`lyn update` queries the latest GitHub release, resolves the native archive for Linux x86_64, Linux ARM64, macOS Apple Silicon, or macOS Intel, verifies its SHA-256, and replaces the active prefix atomically. `lyn upgrade` is an alias.

```sh
lyn update --check
lyn update
lyn update --version v1.0.2   # pin or roll back
lyn upgrade
```

The active prefix comes from the running binary: `/usr/local/bin/lyn` maps to `/usr/local`, and `~/.local/bin/lyn` maps to `~/.local`. Set `LYN_PREFIX` for a custom install. `LYN_API_URL` and `LYN_RELEASE_URL` point the check and download at a mirror or test server; `LYN_REPO` changes the repository slug.

---

## Ecosystem

Three official repositories extend Lyn into agent tooling, persistent data, and WebAssembly deployment:

| Repository | Scope |
| --- | --- |
| [`Exelyn-Research/lyn-mcp`](https://github.com/Exelyn-Research/lyn-mcp) | Contract-verified Model Context Protocol (MCP) server SDK and starter. |
| [`Exelyn-Research/lyn-supabase`](https://github.com/Exelyn-Research/lyn-supabase) | Contract-verified Supabase Auth, PostgREST, and Storage client. |
| [`Exelyn-Research/lyn-vercel-starter`](https://github.com/Exelyn-Research/lyn-vercel-starter) | One-click Vercel WebAssembly (`wasm32-wasi`) + Supabase starter template. |

## Contracts

Contracts are written next to the function or struct they protect. They are not comments and they are not a separate specification file.

<p align="center">
  <a href="docs/contract-card.md">
    <img src="assets/lyn-contract-card.png" alt="Lyn v1.3.0 contract verification card: struct invariants, requires and ensures clauses, a fail-closed policy gate, and kernel audit output" width="100%">
  </a>
</p>

<p align="center"><sub>Contract verification at a glance. <a href="docs/contract-card.md">Open the annotated preview and notes</a>.</sub></p>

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
lyn verify src/                 # recursively verify every .lyn file
lyn verify src/ --ai-json
lyn verify src/ --prove
```

---

## Theorem Proving

<a id="proving"></a>

`lyn verify --prove` translates integer and boolean contracts into SMT-LIB2, asks Z3, and reports each clause as `proven` or as a counterexample with a model. A proved denominator lets the C99 emitter remove a runtime divide-by-zero guard; unproved divisions keep it.

```lyn
struct Counter {
    value: int = 0
    invariant value >= 0
}

fn inc(x: int) -> int
    requires x >= 0
    ensures result == old(x) + 1
{
    return x + 1
}

fn main() -> int {
    return inc(1)
}
```

```sh
lyn verify src/contracts.lyn --prove --ai-json
```

The final JSON line is the proof report:

```json
{
  "ok": true,
  "proofs": [
    { "function": "inc", "clause": "ensures #1", "status": "proven" }
  ],
  "counterexamples": [],
  "z3": true
}
```

When a clause does not hold, the command exits non-zero and returns a concrete model:

```json
{
  "ok": false,
  "counterexamples": [
    {
      "function": "bad",
      "clause": "ensures #1",
      "status": "counterexample",
      "model": "(define-fun v_x () Int 0) ..."
    }
  ],
  "z3": true
}
```

Struct invariants remain checked at construction and field assignment. The prover handles integer and boolean contracts; strings and heap shapes stay with the runtime contract guards.

---

## Structured Diagnostics

<a id="diagnostics"></a>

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

Every diagnostic carries a stable code (`E1xxx` syntax, `E2xxx` contracts, `E3xxx` types), a source location, and a hint. A tool can read the object, change one call site, and re-run the verifier without parsing compiler prose.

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

### HTTPS client

Outbound requests use the same `std.net.http` module. TLS verification is on by default: the peer certificate and hostname are checked against the system trust store. `http.set_timeout(ms)` bounds each request.

```lyn
import std.io
import std.json
import std.net.http

fn main() -> int {
    let headers: Map<str, str> = map()
    match http.get("https://api.github.com/zen", headers) {
        ok(res) => io.println("GET {res.status()}: {res.text()}")
        err(msg) => io.eprintln("GET failed: {msg}")
    }

    let mut post_headers: Map<str, str> = map()
    post_headers.set("Content-Type", "application/json")

    let payload = json.object()
    json.set_bool(payload, "ok", true)
    json.set_str(payload, "service", "lyn")

    match http.post("https://httpbin.org/post", json.encode(payload), post_headers) {
        ok(res) => io.println("POST {res.status()}")
        err(msg) => io.eprintln("POST failed: {msg}")
    }
    return 0
}
```

Responses expose `status()`, `text()`, and `header(name)`. `http.stream_post(url, body, headers, cb)` streams a response body through a callback when the payload is too large to buffer.

---

## C FFI and WebAssembly

<a id="ffi-wasm"></a>

Lyn calls C directly. `extern "C"` declares the symbol, `@link("name")` adds the
library, and contracts are checked before control crosses into foreign code.

```lyn
import std.io

@link("m")
extern "C" fn cos(x: float) -> float

@link("c")
extern "C" fn strlen(s: cstr) -> int
    requires s != null
    ensures result >= 0

fn main() -> int {
    let n = strlen("hello")
    io.println("len={n} cos0={cos(0.0)}")
    return 0
}
```

`cstr` is a borrowed NUL-terminated C string and converts implicitly to `str`
when it returns to Lyn. `ptr` is an opaque C pointer, and `null` is a real
literal that contracts can reject. `examples/ffi_libc` exercises libc and libm,
including a rejected `strlen(null)` call.

The same source can target WebAssembly:

```sh
lyn build src/main.lyn --target wasm32-wasi -o app.wasm
lyn run src/main.lyn --target wasm32-wasi
lyn build src/main.lyn --target wasm32-wasi --emit-c app.c
```

The WASI target uses clang and wasi-libc and links the portable core runtime:
ARC, strings, lists, maps, options/results, JSON, contracts, and printing.
HTTP, sockets, subprocesses, the native database engine, and C FFI stay
native-only; a wasm build rejects `extern "C"` declarations instead of
emitting an ABI-mismatched module. The module exports `_start` and `__main_void`; `lyn run` uses `wasmtime` when it
is installed and otherwise Node's WASI shim. `--emit-c` stops after generating
C99 so agents and auditors can inspect the lowering.

```sh
$ lyn doctor
  WebAssembly      : ready (wasm32-wasi)
```

---

## Traits, C Imports, and Portable Builds

Lyn 1.3 adds trait-based static and dynamic dispatch, C header imports, source-mapped C99, static linking, and a Windows C-emission target:

```lyn
trait StorageBackend {
    fn get(self, key: str) -> str requires key != ""
}

impl StorageBackend for FileStore {
    fn get(self, key: str) -> str { return self.root + key }
}

fn load<T: StorageBackend>(store: T, key: str) -> str {
    return store.get(key)
}

let backend: dyn StorageBackend = FileStore { root: "/data/" }
```

`impl` methods inherit trait contracts. Concrete receivers dispatch directly; `dyn Trait` and bounded generics use an ARC-managed vtable. `@cimport("math.h")` includes a C header and binds common functions and constants without hand-written `extern` declarations.

```sh
lyn build src/main.lyn -o app --release --static   # zero-dependency native binary
lyn build src/main.lyn --target windows-x86_64 --emit-c app.c
lyn build src/main.lyn --emit-c app.c --no-line-directives
```

Generated C carries `#line` directives by default, so sanitizer and compiler diagnostics map to the `.lyn` source. `--static` omits curl/TLS and links only libc; cross-compiling a Windows executable requires `x86_64-w64-mingw32-gcc`, while C emission works without it.

## Architectural & Measured Profile

<a id="profile"></a>

Lyn 1.3.0 is measured on a release build with `cc -O2` on a 4-core x86_64 Linux host. The harness is reproducible with `./benchmarks/run_benchmarks.sh`; raw results live in `benchmarks/results.md`.

<p align="center">
  <img src="assets/metrics.svg" alt="Lyn v1.3.0 measured profile: 146 ms compile, 27 MB peak RSS, 111 KB CLI binary, 25,185 req/s at 0.872 ms p99" width="100%">
</p>

| Lyn v1.3.0, release build | Measured |
| --- | ---: |
| Compile, recursive `fib(32)` | **146 ms** |
| Peak compile RSS | **27 MB** |
| CLI binary, `-O2 -s` | **111 KB** |
| Full SaaS binary, SPA + contracts | **199 KB** |
| HTTP throughput, 5,000 keep-alive requests | **25,185 req/s** |
| HTTP p99 latency | **0.872 ms** |
| Endurance soak | **148,393 requests at 2.04 MB flat RSS** |
| Full SaaS build | **0.57 s** |
| Compiler binary, `-O2 -s` | **459 KB** |

The SaaS numbers come from `examples/exelyn_agent_cloud`; the HTTP numbers use the same minimal keep-alive handler across the harness. These are single-host engineering measurements, useful for regression tracking and build sizing.

### Multi-Language Systems Matrix

The matrix compares architecture and delivery model, not benchmark scores. The Lyn column is measured above; the other columns describe each toolchain's published design and packaging model.

| Dimension | **Lyn** | **Rust** | **Go** | **Zig** | **C++20** | **Anthropic Rattle** |
| --- | --- | --- | --- | --- | --- | --- |
| **Memory Model** | Deterministic ARC + scope destructors; no GC or lifetime annotations | Ownership and borrow checker; compile-time lifetimes; deterministic drops | Concurrent tracing GC; escape analysis | Manual allocation with explicit allocators; `defer` | Manual memory and RAII; deterministic destruction | Proof-oriented runtime with dependent-type research |
| **Compilation Pipeline** | Lexer → parser → type/contract verifier → ARC pass → C99 → system `cc` | HIR → MIR → LLVM; monomorphization | SSA → native backend; package-at-a-time compilation | LLVM or self-hosted backend; `comptime` | Templates → LLVM / GCC / MSVC; heavy header model | AnTT dependent types → x86; research pipeline |
| **Formal Verification** | Built-in `requires` / `ensures` / `invariant` / `old`; static checks, runtime guards, Z3 SMT `--prove` | No built-in contracts; external crates and macros | No built-in contracts; tests and external tools | No built-in contracts; tests and external tools | Contracts arrive in C++26; current code uses assertions and external tools | Dependent types and formal proof obligations through AnTT |
| **Package Management** | Content-addressed Git cache; `lyn add`, `lyn.lock`, `lyn fetch`, `--offline` verification | Cargo registry, `Cargo.toml`, `Cargo.lock` | Go modules, `go.mod`, `go.sum` | `build.zig.zon` dependency graph | vcpkg, Conan, CMake FetchContent, system packages | Research toolchain; dependency model tied to AnTT proofs |
| **AI Diagnostics** | `--ai-json` with stable code, kind, message, line, col, hint; `lyn doc --ai`; Z3 counterexample JSON | `cargo --message-format=json`; rustc text diagnostics | Compiler text and `go vet -json` | Compiler text and verbose build output | Compiler text; Clang `-fdiagnostics-format=json` | Type errors and proof obligations |
| **Binary Footprint** | 111 KB CLI; 199 KB full SaaS; links libc | 300 KB to several MB depending on std and allocator | 2–8 MB static; runtime included | Small; depends on libc and allocator | 16 KB minimal plus libc/libstdc++ | Research artifact; footprint tied to proof runtime |

### Six-Language Measured Comparison

The rows below separate measurements from cited baselines. Rust, Go, Zig and
Anthropic Rattle are not installed on this host, so their compile, binary and
HTTP figures are architectural ranges from their published toolchains, not
numbers produced by this harness.

| Language | Host status | Compile | Binary | HTTP req/s | p99 | Contracts |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| **Lyn** | measured | **146 ms** | **111 KB** | **25,185** | **0.872 ms** | `requires` / `ensures` / `invariant` / `old` |
| **Rust** | toolchain absent | baseline: slower than C | 300 KB–2 MB typical | baseline: LLVM-class | baseline: low | external crates/macros |
| **Go** | toolchain absent | baseline: fast | 2–8 MB static | baseline: GC runtime | baseline: low ms | none |
| **C++20** | measured (g++) | **78 ms** | **16 KB** | **31,382** | **2.115 ms** | none until C++26 |
| **Zig** | toolchain absent | baseline: fast | 100 KB–1 MB typical | baseline: native | baseline: low | none |
| **Anthropic Rattle** | research preview absent | research toolchain | research artifact | not packaged | not packaged | dependent-type / AnTT proofs |

Raw output: `benchmarks/results.md`. The harness measures recursive `fib(32)`,
peak compiler RSS, stripped binary size, and 5,000 keep-alive HTTP requests
over 50 connections, taking the median of three runs.

Lyn occupies a deliberate point in this space: a 459 KB compiler, millisecond builds, contracts that application code can use directly, and one native binary for services and tooling. It does not try to match Rust's zero-cost generic model, Go's ecosystem breadth, Zig's `comptime`, or C++'s raw control.

---

<details>
<summary><strong>CLI reference</strong></summary>

<br>

| Command | Purpose |
| --- | --- |
| `lyn init <project>` | Scaffold `lyn.toml`, `src/main.lyn`, `src/util.lyn`, `AGENTS.md` |
| `lyn run <file> [--target wasm32-wasi]` | Compile and execute in one step |
| `lyn build <file> -o <out> [--release] [--asan] [--target wasm32-wasi] [--emit-c out.c]` | Emit a native binary or WASI module; keep the generated C with `LYN_KEEP_C=1` or write it with `--emit-c` |
| `lyn verify <file> [--ai-json] [--prove]` | Parse, type-check, and optionally prove contracts with Z3 |
| `lyn fmt <file>` | Deterministic formatter; `--check` for CI |
| `lyn doc [--ai]` | Print the language, contract, and stdlib reference |
| `lyn test [path] [--fuzz N] [--asan]` | Run inline `test` blocks and optional contract fuzzing |
| `lyn lsp` | Start the stdio Language Server (hover, definition, symbols, completion) |
| `lyn doctor` | Report version, `LYN_HOME`, C compiler, ASan, WASI, readiness |
| `lyn add <url>[@tag]` | Install a Git dependency into the content-addressed cache |
| `lyn fetch` | Restore dependencies recorded in `lyn.lock` |
| `lyn update [--check] [--version <tag>]` | Check for or install a verified release; pin or roll back with a tag |
| `lyn upgrade` | Alias for `lyn update` |

</details>

<details>
<summary><strong>Standard library</strong></summary>

<br>

`std.*` modules are built into the compiler and runtime. Importing them does not read files from disk; the `std/` directory is an offline reference for editors and tooling.

| Module | Import | Surface |
| --- | --- | --- |
| io | `import std.io` | Printing, stdin, args, environment, process exit |
| fs | `import std.fs` | File and directory operations |
| json | `import std.json` | JSON values, parsing, encoding, typed setters |
| crypto | `import std.crypto` | SHA-256, HMAC, random tokens |
| db.sqlite | `import std.db.sqlite` | Embedded JSON document store with WAL replay |
| net.http | `import std.net.http` | HTTP server, routing, SSE, static mounts, rate limits, WebSocket |
| time | `import std.time` | Monotonic/unix clocks, ISO-8601, sleep |
| sync | `import std.sync` | Mutex values and locked callbacks |
| process | `import std.process` | Subprocesses, cwd, environment |
| regex | `import std.regex` | Compile, match, find, replace |
| log | `import std.log` | Structured stderr logging and JSON mode |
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

## Git Package Manager

<a id="packages"></a>

`lyn add` clones a dependency at a Git tag, hashes its source tree, stores it in a content-addressed cache, and records the exact revision in `lyn.lock`. Builds with `--offline` refuse a cache whose tree hash no longer matches the lock.

```sh
lyn init billing
cd billing
lyn add https://github.com/acme/ledger.git@v1.3.0
lyn fetch
lyn build src/main.lyn -o app --release --offline
```

`lyn add` updates `lyn.toml`:

```toml
[dependencies]
ledger = { git = "https://github.com/acme/ledger.git", tag = "v1.3.0" }
```

and writes a reproducible lock entry:

```toml
[[package]]
name = "ledger"
git = "https://github.com/acme/ledger.git"
tag = "v1.3.0"
rev = "b8320f29e78f6c0af695390b51f89494a3d54910"
hash = "sha256:01609ee8022d69fcaa6fcd36187b090d45a188b5fc46ef2fa86da1aa04dc73b3"
path = "/home/you/.cache/lyn/packages/ledger-01609ee8022d69fc"
```

Import the package by the name recorded in `lyn.toml`; its declarations join the program namespace:

```lyn
import std.io
import ledger

fn main() -> int {
    io.println(ledger_total())
    return 0
}
```

`lyn fetch` restores a missing cache from `lyn.toml`. `--offline` then verifies every lock hash before compiling, so CI can build with no network and no silent dependency drift.

---

## Full-Stack Example

<a id="full-stack-example"></a>

`examples/exelyn_agent_cloud` is a complete agent-workflow SaaS written in Lyn: authentication, credit accounting, API keys, agent CRUD, verification logs, SSE streaming, and an embedded Dark Liquid Glass SPA. The server, data layer, contracts, and frontend compile into one binary.

<p align="center">
  <img src="examples/exelyn_agent_cloud/docs/landing.png" alt="Exelyn Agent Cloud landing page" width="100%">
</p>

| Layer | Implementation |
| --- | --- |
| HTTP server | `std.net.http` — worker pool, routing, path params, SSE, keep-alive, WebSocket |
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

The example is 1,665 lines of Lyn. The release binary is 199 KB and links only libc. The E2E suite walks signup → login → agent CRUD → key issue → contract-verified run → credit ledger → stats/logs → playground → SSE → cross-account isolation → teardown.

---

## Verification

```sh
python3 tests/run_tests.py                       # language + contract suite
python3 tests/run_asan.py                        # same suite with AddressSanitizer
python3 tests/compiler_regressions_test.py       # generated-C loop and lambda fmt regression
python3 tests/http/load_test.py                  # 2,000 requests, 100 connections
python3 tests/http/rate_limit_test.py            # burst -> 200, overflow -> 429
python3 tests/http/keep_alive_test.py            # reused HTTP/1.1 + HTTP/1.0 close
python3 tests/editor_syntax_test.py              # editor syntax, MIME, installer assets
python3 tests/ffi_test.py                        # C FFI, cstr, null contracts, ASan
python3 tests/wasm_test.py                       # WASI build, run, emit-c, contracts
python3 examples/exelyn_agent_cloud/tests/e2e.py http://127.0.0.1:8080
./benchmarks/run_benchmarks.sh                   # empirical benchmark table
```

v1.3.0 adds traits and dynamic dispatch (`trait`, `impl`, `dyn`, bounded
generics), `@cimport(...)` bindings, source-mapped C99 (`#line`), `--static`
linking, a `windows-x86_64` target, and C FFI (`extern "C"`, `@link`, `cstr`,
`ptr`, `null`), plus a `wasm32-wasi` target with `--emit-c`. It builds on v1.1.0, which added capturing
and block-body closures, local multi-file imports, top-level `test` blocks with
contract fuzzing, `lyn lsp`, WebSocket routes, thread-safe HTTP rate limits, and
the `std.time`, `std.sync`, `std.process`, `std.regex`, and `std.log` modules.
The `lyn init` scaffold writes `AGENTS.md` for agent-assisted projects.

v1.0.1 fixes three production issues found by an external Lyn service: nested
loops no longer emit a C identifier that can collide with system headers, return
values are evaluated before ARC scope cleanup (including `Result` method calls),
and HTTP/1.0 connections close cleanly while HTTP/1.1 keep-alive remains reusable.

Current results:

| Suite | Result |
| --- | ---: |
| Language + contracts | 57 / 57 |
| AddressSanitizer | 47 / 47, zero leaks |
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
| Strict C99 + ASan | `python3 tests/enterprise/strict_compiler_test.py` | **Strict `-Werror -pedantic` C99 compliance** for the compiler, 10 runtime objects and 2 generated programs; ASan+UBSan clean |
| HTTP/JSON fuzz | `python3 tests/enterprise/http_json_fuzz_test.py` | 201 malformed/valid requests, 0 failures |
| WAL crash recovery | `python3 tests/enterprise/db_crash_recovery_test.py` | **8/8 WAL crash-recovery scenarios**, including SIGKILL, recover a valid prefix |
| Endurance soak | `python3 tests/enterprise/endurance_test.py --seconds 20 --threads 8` | **148,393-request soak test at 2.04 MB flat RSS**; 7,420 req/s, p99 2.635 ms, 0 errors |

Measured on this host with GCC 14.2.0:

| Enterprise metric | Result |
| --- | ---: |
| Compiler fuzz cases | 615 |
| Compiler fuzz max verify / build | 9.68 ms / 68.10 ms |
| Strict generated C, full SaaS | 204,799 bytes |
| HTTP fuzz p99 / max | 0.603 ms / 4.013 ms |
| Rate limiter burst / overflow | 30 × 200 / 50 × 429 |
| WAL max recovery | 119.5 ms |
| Soak throughput / p99 | 7,419.6 req/s / 2.635 ms |
| Soak RSS start / end | 1,932 / 1,940 KB |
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
examples/   exelyn_agent_cloud — full-stack agent workflow SaaS in Lyn
assets/     Logo, banner, metrics, and contract verification card
docs/       Contract card preview and verification notes
SPEC.md     Language specification
```

The language specification is in [SPEC.md](SPEC.md). The compiler is C11; the generated code is C99. `lyn doctor` is the fastest way to check a new host.

---

## License

Apache-2.0 © 2026 **Exelyn-Research**

Lyn is developed by Exelyn-Research. The compiler, runtime, standard library reference, and examples are released under the Apache License 2.0. See [LICENSE](LICENSE).

`#SystemsProgramming` `#CompilerDesign` `#DesignByContract` `#FormalVerification` `#AgentWorkflows` `#OpenSource` `#ExelynResearch`
