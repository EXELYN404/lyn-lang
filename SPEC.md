<p align="center">
  <img src="assets/logo.svg" width="48" height="48" alt="Lyn">
</p>

# Lyn Language Specification — v1.3.0

**Exelyn-Research** · file extension `.lyn` · CLI binary `lyn`

Lyn is a statically typed, contract-verified, compiled language engineered for
**automated development workflows**. It compiles `.lyn` source to native standalone binaries
through a small C11 compiler: `Lexer → Parser (AST) → Type & Contract Verifier →
ARC Pass → C99 Emitter → cc`. No LLVM, no Rust toolchain, no GC.

Design priorities, in order:

1. **Contract-based correctness** — `requires` / `ensures` / `invariant` are
   first-class, statically analysed where possible and proven at runtime
   otherwise, with machine-readable diagnostics for automated self-healing loops.
2. **Token efficiency** — minimal punctuation, interpolation, `?`, pipelines.
3. **Deterministic memory safety** — reference counting with scope destructors;
   no lifetime annotations.

---

## 1. Toolchain

| Command | Behaviour |
| --- | --- |
| `lyn init <project>` | Creates `<project>/lyn.toml` and `<project>/src/main.lyn` |
| `lyn run <file.lyn> [--target wasm32-wasi] [-- args]` | Compiles and executes; WASI runs through `wasmtime` or Node |
| `lyn build <file.lyn> [-o out] [--release] [--static] [--target native|wasm32-wasi|windows-x86_64] [--emit-c out.c] [--no-line-directives]` | Emits a native binary, static binary, WASI module, or Windows C99; `--emit-c` writes generated C with `#line` source maps |
| `lyn verify <file.lyn> [--ai-json]` | Type + contract verification only; no code generation |
| `lyn fmt <file.lyn> [--check]` | Deterministic canonical formatting |
| `lyn doc [--ai]` | Compact language and standard-library reference |
| `lyn doctor` | Report version, `LYN_HOME`, C compiler, sanitizers, and readiness |
| `lyn add <git-url>[@tag]` | Install a content-addressed Git dependency |
| `lyn fetch` | Restore dependencies recorded in `lyn.toml` |
| `lyn update [--check] [--version <tag>]` | Check for or install a verified release; pin or roll back with a tag |
| `lyn upgrade` | Alias for `lyn update` |
| `lyn version` / `lyn help` | Toolchain info |

`lyn update` queries the latest GitHub release, compares it with the running
version, downloads `lyn-linux-x86_64.tar.gz`, verifies its published SHA-256,
and atomically replaces `bin/lyn`, `share/lyn/runtime`, `share/lyn/std`,
`share/lyn/editors`, and `share/lyn/SPEC.md`. The active prefix is derived from
the running binary (`/usr/local/bin/lyn` → `/usr/local`); `LYN_PREFIX` overrides
it. `LYN_REPO`, `LYN_API_URL`, and `LYN_RELEASE_URL` support mirrors and offline
test servers. `lyn update --check` never writes files, and
`lyn update --version <tag>` installs a specific release for pinning or rollback.

`lyn verify --ai-json` prints one JSON document to stdout:

```json
{
  "tool": "lyn", "version": "1.3.0", "file": "src/main.lyn",
  "ok": false, "errors": 1, "warnings": 0,
  "diagnostics": [
    {
      "code": "E2003", "severity": "error", "kind": "contract_call_violation",
      "message": "precondition of `transfer_credits` may be violated: requires amount > 0, got amount = -5",
      "line": 14, "col": 5, "end_line": 14, "end_col": 41,
      "symbol": "transfer_credits",
      "hint": "pass amount > 0 or relax the precondition",
      "context": { "requires": "amount > 0", "argument": "amount", "value": "-5" }
    }
  ]
}
```

Exit codes: `0` ok · `1` toolchain/IO error · `2` compile or verify failure ·
`3` runtime contract violation · `4` runtime panic (bounds, div-by-zero, unwrap).

Runtime contract violations print a structured line to stderr and exit `3`:

```
lyn: contract violation: requires `amount > 0` in fn transfer_credits (src/main.lyn:12)
```

---

## 2. Lexical structure

* Line comments `// …`, block comments `/* … */` (non-nesting).
* Identifiers `[A-Za-z_][A-Za-z0-9_]*`.
* Integers: `123`, `1_000`, `0xFF`, `0b1010`. 64-bit signed, wrapping on overflow.
* Floats: `1.5`, `1e9`, `2.5e-3`.
* Strings: `"text"` with escapes `\n \t \r \" \\ \{ \0` and **interpolation**
  `{expr}`. A literal brace is written `\{` / `\}`.
* Raw strings: `r"…"`, `r#"…"#`, `r##"…"##` (up to 8 `#`). No escapes, no
  interpolation.
* Operators: `+ - * / % == != < <= > >= && || ! = += -= *= /= -> => |> ? . , : ;`
  `( ) [ ] { } ..`
* Newlines are insignificant; statements are newline- or `;`-separated.

---

## 3. Types

| Type | Meaning |
| --- | --- |
| `int` | signed 64-bit integer |
| `float` | IEEE-754 double |
| `str` | immutable reference-counted UTF-8 string |
| `bool` | `true` / `false` |
| `void` | absence of a value |
| `List<T>` | growable array |
| `Map<K,V>` | hash map; `K` ∈ {`str`, `int`} |
| `Option<T>` | `some(v)` or `none()` |
| `Result<T>` | `ok(v)` or `err(message: str)` |
| `Channel<T>` | bounded multi-producer/multi-consumer queue |
| `Task<T>` | handle returned by `spawn`; `await` or `join` |
| `Mutex<T>` | lock-protected value; `lock`, `unlock`, `with_lock` |
| `ProcessOutput` | exit code and captured stdout/stderr from `std.process` |
| `Regex` | compiled pattern handle from `std.regex` |
| `HttpRequest`, `HttpResponse` | builtin handles from `std.net.http` |
| `WebSocket` | upgraded full-duplex connection handle |
| `cstr` | borrowed NUL-terminated C string (`const char *`) |
| `ptr` | opaque C pointer (`void *`) |
| `null` | null literal and null pointer type |
| `Name` | user struct |
| `dyn Trait` | ARC-managed trait object with a vtable |
| `T` in `fn<T: Trait>` | bounded generic resolved statically |

`int` widens to `float` implicitly in arithmetic and calls. `cstr` converts
implicitly to `str` when passed to a Lyn function. No other implicit conversions
exist. `null` is assignable to `cstr`, `ptr`, and nullable handles; contracts
should reject it where a non-null pointer is required.

---

## 4. Declarations

```lyn
import std.io
import std.net.http
@cimport("math.h")             // binds sqrt/pow/M_PI and common libc helpers

const MAX_QUOTA: int = 100_000

struct ApiKey {
    id: str
    quota: int = 1000          // default value
    invariant quota >= 0       // checked on construction and on field mutation
}

trait Storage {
    fn get(self, key: str) -> str requires key != ""
}

impl Storage for FileStore {
    fn get(self, key: str) -> str { return self.root + key }
}

fn load<T: Storage>(store: T, key: str) -> str {
    return store.get(key)
}

let backend: dyn Storage = FileStore { root: "/data/" }

fn transfer_credits(balance: int, amount: int) -> Result<int>
    requires amount > 0
    requires balance >= amount
    ensures result >= 0
{
    return ok(balance - amount)
}
```

* `trait` declares method signatures; `impl Trait for Type` supplies them.
  Trait contracts are inherited by implementations. `dyn Trait` and bounded
  generics dispatch through an ARC-managed vtable.
* `@cimport("header.h")` includes a C header and binds its common functions and
  numeric constants without hand-written `extern` declarations.
* `requires` — precondition, evaluated on entry.
* `ensures` — postcondition, evaluated before every `return`; `result` binds the
  returned value, and `old(expr)` re-reads a parameter or module global as it was
  on entry (snapshotted once, retained for the call).
* `invariant` — struct predicate over fields, enforced after construction and
  after each field assignment on that struct.
* Contract expressions are `bool`, may reference parameters (and `result` in
  `ensures`), `const`s, and struct fields.
* A function whose body never returns on some path and has a non-`void` return
  type is a compile error (`E3010 missing_return`).

### Module-level state

`let` and `let mut` are also allowed at the top level. Module globals are
initialised once at start-up, in declaration order, before `main` runs; `let`
globals are read-only after that, `let mut` globals are writable from any
function. They are lowered to `g_<name>` in the generated C and follow the same
ARC rules as locals.

```lyn
let mut boot_ms: int = time.now_ms()
let mut log_seq: int = 0

fn next_seq() -> int
    ensures result > 0
{
    log_seq = log_seq + 1
    return log_seq
}
```

Contracts are proof guards, not input validation: a violated `requires` aborts
the process with a structured panic. Validate untrusted input at the boundary
(a request handler, a CLI argument) and let the contract document what the
function is allowed to assume.

---

## 5. Statements

```lyn
let x = 10                     // immutable
let mut count: int = 0         // mutable, explicit type
count += 1                     // += -= *= /= also on fields and indices
if cond { … } else if cond { … } else { … }
while cond { … }
for item in list { … }         // iterate List<T>
for i in 0..n { … }            // i in [0, n)
match value {
    0 => { … }
    1 | 2 => { … }
    "ok" => { … }
    _ => { … }
}
return expr
break
continue
expr                           // expression statement (calls)
```

`test "name" { … }` is a top-level test block. `lyn test [path] [--fuzz N]`
compiles each target in test mode, runs every `test` block, and optionally
fuzzes scalar function parameters against their contracts. `lyn build file
--test` embeds the same runner in a normal build.

`match` arms support integer, string, boolean literals, `|` alternatives,
range patterns `a..b`, `ok(x)`, `err(x)`, `some(x)`, `none`, and `_`.
Arms are blocks `{ … }` or single expressions.

---

## 6. Expressions

| Form | Example |
| --- | --- |
| literal | `42`, `3.14`, `"hi"`, `true` |
| interpolation | `"Agent {id} status: {status}"` |
| list | `[1, 2, 3]`, `[]` |
| struct literal | `ApiKey { id: "k1", quota: 5 }` (omitted fields use defaults) |
| call | `sha256(data)` |
| method | `list.push(x)`, `s.len()`, `r.unwrap()` |
| field | `key.quota` |
| index | `list[0]`, `m["k"]` |
| unary | `-x`, `!ok` |
| binary | `a + b`, `a && b`, `a == b` (`&&` and `||` short-circuit) |
| pipeline | `data \|> filter(positive) \|> map(double)` |
| lambda | `\|x: int\| x * 2` (captures outer locals by value) |
| block lambda | `\|x: int\| { let y = x + 1  return y }` |
| error propagation | `let user = db.get_user(id)?` |
| ternary-free | use `if` expressions: `let n = if ok { 1 } else { 0 }` |

**Higher-order list methods** take a *one-parameter* lambda:
`xs.filter(|x| x > 0)`, `xs.map(|x| x.name)`, `xs.for_each(|x| io.println(x))`,
`xs.sort_by(|x| key)`. `sort_by` is a **key extractor**, not a comparator:
each element is projected to an int or float and the list is sorted ascending.
Sort descending by negating the key (`xs.sort_by(|x| 0 - x.score)`). A lambda
with the wrong arity is rejected with `E3024 bad_lambda_arity`.

Lambdas capture outer locals by value. The compiler builds an ARC-managed
environment: reference captures are retained when the closure is created and
released when it dies. Captured values are read-only snapshots; mutate through
a reference type when shared state is required. Closures work in `filter`,
`map`, `sort_by`, HTTP route handlers, `spawn`, and `with_lock`. A lambda body
may be an expression or a block; a block returns its last expression or an
explicit `return`.

**Pipeline semantics:** `value |> f(a, b)` ≡ `f(value, a, b)`; the piped value
becomes the **first** argument. Chains associate left.

**Precedence** (loosest → tightest): `|>` · `||` · `&&` · `== !=` · `< <= > >=` ·
`..` · `+ -` · `* / %` · unary `- !` · postfix `. [] ()` · primary.

---

## 7. Memory model

Every heap value (`str`, `List`, `Map`, `Option`, `Result`, struct instance,
runtime handle) carries a 64-bit reference count.

* Locals own one reference; released at end of scope, including on `return`,
  `break`, and `continue`.
* Function arguments are **borrowed**; returns are **owned**.
* Storing into a container or struct field retains.
* Cycles are impossible in v1: structs cannot contain themselves except through
  `List<Self>`… which is rejected (`E3020 recursive_value_type`). All values are
  trees, so refcounting is complete: **zero leaks, zero use-after-free**.

---

## 7.1 C FFI

`extern "C"` declares a C symbol without a Lyn body. `@link("name")` adds the
library to the native link line (`-lname`). The compiler emits a `lyn_ffi_<name>`
wrapper with an `__asm__("<name>")` alias, so calls link directly against libc
or a system library.

```lyn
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

* `cstr` arguments accept Lyn `str` values and C string literals; the runtime
  keeps the temporary alive for the call.
* A returned `cstr` converts to an owned Lyn `str` through `lyn_cstr_to_str`.
* Contracts on extern functions are checked at the Lyn call boundary before the
  foreign function runs. A failed precondition exits with code `3`.
* FFI is native-only. The `wasm32-wasi` target rejects `extern "C"` declarations
  at compile time rather than emitting a module with a mismatched C ABI.

## 8. Standard library

Modules are built into the runtime; `import` makes their namespace available.

### `std.io`
`io.print(v)` `io.println(v)` `io.eprintln(v)` `io.read_line() -> Option<str>`
`io.read_file(p) -> Result<str>` `io.args() -> List<str>` `io.env(k) -> Option<str>`
`io.exit(code: int)`

### `std.fs`
`fs.read(p) -> Result<str>` `fs.write(p, s) -> Result<bool>` `fs.append(p, s) -> Result<bool>`
`fs.exists(p) -> bool` `fs.remove(p) -> Result<bool>` `fs.list(p) -> Result<List<str>>`
`fs.mkdir(p) -> Result<bool>`

### `std.json`
`json.encode(v) -> str` `json.decode(s) -> Result<Json>`
`json.get(v, path) -> Option<str>` `json.get_int(v, path) -> Option<int>`
`json.get_bool(v, path) -> Option<bool>` `json.get_list(v, path) -> List<Json>`
`json.str(v)`, `json.int(v)`, `json.bool(v)`, `json.kind(v) -> str`
`json.object() -> Json`, `json.set(v, key, value)`, `json.push(v, value)`
`json.parse_or(s, fallback) -> Json`

### `std.crypto`
`crypto.sha256(s) -> str` (hex) `crypto.hmac_sha256(k, m) -> str`
`crypto.random_token(bytes: int) -> str` (hex) `crypto.uuid() -> str`
`crypto.constant_eq(a, b) -> bool`

### `std.db`
Persistent embedded engine: write-ahead log + in-memory index + snapshot
compaction, opened with `db.open(path)`. Records are JSON objects keyed by
`id`. There is no SQL dialect and no SQLite dependency: the store is a
purpose-built WAL engine so a Lyn binary stays dependency-free.

`db.open(path) -> Result<Db>` `db.insert(db, table, doc: Json) -> str` (returns id)
`db.get(db, table, id) -> Option<Json>` `db.all(db, table) -> List<Json>`
`db.update(db, table, id, doc) -> bool` `db.delete(db, table, id) -> bool`
`db.find(db, table, field, value) -> Option<Json>` `db.count(db, table) -> int`
`db.flush(db)` `db.close(db)`

### `std.net.http`
`http.server() -> HttpServer`
`http.route(srv, method, pattern, handler: fn(HttpRequest) -> HttpResponse)`
  — pattern segments starting with `:` are path params (`/api/agents/:id`)
`http.static(srv, prefix, dir)` — serve files from `dir` under `prefix`
`http.json(status: int, body: str) -> HttpResponse`
`http.text(status, body)`, `http.html(status, body)`, `http.redirect(url)`
`http.sse(events: List<str>) -> HttpResponse` — `text/event-stream`, one
  `data:` frame per element, flushed incrementally
`http.serve(srv, port: int) -> Result<bool>` — thread pool, keep-alive, blocking
`srv.listen() -> Result<bool>` — starts the server with its configured host/port
`srv.rate_limit(prefix: str, max_requests: int, window_sec: int)` — thread-safe
  token bucket applied to matching paths; excess requests get `429` and
  `Retry-After`
`srv.ws(pattern, handler: fn(WebSocket, str) -> void)` — WebSocket upgrade;
  ping/pong and close frames are handled by the runtime
`WebSocket.send(text)`, `ws.send_binary(bytes)`, `ws.close(code, reason)`
`req.method`, `req.path`, `req.body`, `req.header(name) -> str`,
`req.query(name) -> Option<str>`, `req.param(name) -> Option<str>`
`http.cors(resp, origin)`

Client helpers: `http.get(url, headers) -> Result<HttpResponse>`,
`http.post(url, body, headers)`, `http.stream_post(...)`,
`http.set_timeout(ms)`, and `http.set_retry(max_retries, backoff_ms)`.

### `std.time`
`time.now_ms() -> int`, `time.now_ns() -> int`, `time.unix_sec() -> int`,
`time.unix_ms() -> int`, `time.iso8601(ms) -> str`, `time.iso8601_now() -> str`,
`time.sleep_ms(ms)`.

### `std.sync`
`sync.mutex(initial) -> Mutex<T>`; `m.lock() -> T`, `m.unlock()`,
`m.with_lock(|v: T| expr)`. Locks are re-entrant per thread and safe across
HTTP workers and spawned tasks.

### `std.process`
`process.run(cmd, args: List<str>) -> Result<ProcessOutput>`,
`process.run_timeout(cmd, args, timeout_ms)`, `process.cwd() -> str`,
`process.set_cwd(path) -> Result<bool>`, `process.env(name) -> Option<str>`,
`process.set_env(name, value) -> bool`. `ProcessOutput` exposes `exit_code`,
`stdout_text`, and `stderr_text`.

### `std.regex`
`regex.compile(pattern) -> Result<Regex>`, `re.is_match(text) -> bool`,
`re.find(text) -> Option<str>`, `re.find_all(text) -> List<str>`,
`re.replace_all(text, replacement) -> str`.

### `std.log`
`log.debug/info/warn/error(msg)`, `log.set_json(on)`, `log.set_level(level)`.
Messages are written to stderr; JSON mode emits one object per line.

### `std.ai`
`ai.tool(name, description, params: Json) -> Json` — JSON-schema tool descriptor
`ai.call(name, args: Json) -> Json` — `{ "tool": …, "arguments": … }`
`ai.result(name, ok: bool, output: str) -> Json`
`ai.validate_args(args: Json, required: List<str>) -> Result<bool>`
`ai.extract_json(text) -> Result<Json>` — pulls the first balanced JSON object
`ai.repair(diag: str) -> str` — turns a diagnostic into a self-healing prompt

---

## 9. Contracts and the verifier

The verifier (`lyn verify`) performs, in order:

1. **Name resolution & types** — undefined symbols, arity, type mismatches,
   mutability, missing returns.
2. **Constant folding** — every contract expression is folded with integer
   interval arithmetic (`[lo, hi]`) over `const`s and literal arguments.
3. **Precondition satisfiability** — a `requires` that folds to `false` is
   `E2001` (function can never be called).
4. **Call-site checking** — for each call whose arguments fold to constants and
   whose callee preconditions fold to a decidable interval, a violation is
   `E2003`, with `context.value` naming the offending argument.
5. **Postcondition reachability** — an `ensures` that folds to `false` for every
   path is `E2002`; one that folds to `true` is a `W2001` (vacuous).
6. **Invariant checking** — `invariant` must be `bool` over declared fields
   (`E2005`), and a literal-constructed struct that violates its own invariant
   is `E2004`.
7. **Proof guard injection** — every unproven contract is emitted as a runtime
   assertion in the generated C (`LYN_CONTRACT`), so the guarantee holds at
   runtime even when static analysis is inconclusive.

Diagnostic codes: `E1xxx` lexical/syntax, `E2xxx` contract, `E3xxx` type/semantic.

---

## 9.1 WebAssembly target

`--target wasm32-wasi` emits a WASI command module with clang and wasi-libc. The
portable core runtime (strings, ARC, containers, JSON, contracts, printing) is
compiled for `wasm32-wasi`; HTTP, sockets, processes, and the native database
engine remain native-only. The module exports `_start` and `__main_void`; `lyn
run --target wasm32-wasi` executes it with `wasmtime` when present, otherwise
through Node's WASI shim.

`--emit-c <path>` writes the generated C99 and stops before invoking the C
compiler, which is useful for auditing code generation and for AI agents that
need to inspect the lowering.

## 10. Grammar (EBNF)

```ebnf
program     = { link | import | const | struct | fn | extern | test } ;
link        = "@link" "(" string ")" ;
import      = "import" dotted ;
const       = "const" ident ":" type "=" expr ;
struct      = "struct" ident "{" { field | invariant } "}" ;
field       = ident ":" type [ "=" expr ] ;
invariant   = "invariant" expr ;
fn          = "fn" ident "(" [ params ] ")" [ "->" type ] { contract } block ;
extern      = "extern" string "fn" ident "(" [ params ] ")" [ "->" type ]
              { contract } [ ";" ] ;
test        = "test" string block ;
contract    = ( "requires" | "ensures" ) expr ;
params      = param { "," param } ;
param       = ident ":" type ;

type        = "int" | "float" | "str" | "bool" | "void" | "cstr"
            | "ptr" [ "<" type ">" ] | "null" | "HttpRequest"
            | "HttpResponse" | "WebSocket" | "ProcessOutput" | "Regex"
            | ident [ "<" type { "," type } ">" ] ;

block       = "{" { stmt } "}" ;
stmt        = let | assign | if | while | for | match | ret | brk | cont | expr_stmt ;
let         = "let" [ "mut" ] ident [ ":" type ] "=" expr ;
assign      = lvalue ( "=" | "+=" | "-=" | "*=" | "/=" ) expr ;
if          = "if" expr block [ "else" ( if | block ) ] ;
while       = "while" expr block ;
for         = "for" ident "in" ( expr ".." expr | expr ) block ;
match       = "match" expr "{" { arm } "}" ;
arm         = pattern { "|" pattern } "=>" ( block | expr ) [ "," ] ;
pattern     = "_" | literal | literal ".." literal | ident "(" ident ")"
            | "ok" "(" ident ")" | "err" "(" ident ")" | "some" "(" ident ")" | "none" ;
ret         = "return" [ expr ] ;
brk         = "break" ; cont = "continue" ;
expr_stmt   = expr ;

expr        = pipeline ;
pipeline    = logic { "|>" logic } ;
logic       = equality { ( "&&" | "||" ) equality } ;
equality    = compare { ( "==" | "!=" ) compare } ;
compare     = range { ( "<" | "<=" | ">" | ">=" ) range } ;
range       = term [ ".." term ] ;
term        = factor { ( "+" | "-" ) factor } ;
factor      = unary { ( "*" | "/" | "%" ) unary } ;
unary       = [ "-" | "!" ] postfix ;
postfix     = primary { "." ident [ "(" args ")" ] | "[" expr "]" | "(" args ")" | "?" } ;
primary     = literal | "null" | ident | list | struct_lit | lambda
            | "(" expr ")" | if_expr ;
lambda      = ( "|" [ param { "," param } ] "|" | "||" ) ( expr | block ) ;
if_expr     = "if" expr block "else" block ;
```
