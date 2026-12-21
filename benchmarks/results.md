# Lyn empirical benchmarks

Generated: 2026-12-21T07:17:58Z

- CPU: AMD EPYC 9B14 (4 cores)
- Lyn: lyn 1.3.0 (C11, ARC, contract-verified)
- C: cc (Debian 14.2.0-19) 14.2.0
- C++: g++ (Debian 14.2.0-19) 14.2.0
- Workload: recursive fib(32), release build, median of 3 runs
- HTTP: 5000 keep-alive requests over 50 connections, minimal "ok" handler
- Toolchains absent on this machine: rustc cargo go zig rattle (not measured; see README for cited baselines)

| Language | Compile ms | Peak compile RSS MB | Binary KB | fib(32) ms | HTTP req/s | HTTP p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Lyn | 146 | 27 | 111 | 10 | 25184.9 | 0.872 |
| C (gcc -O2) | 63 | 26 | 16 | 4 | 31050.5 | 2.028 |
| C++ (g++ -O2) | 78 | 28 | 16 | 4 | 31382.0 | 2.115 |

## Six-language comparison

| Language | Host status | Compile ms | Binary KB | HTTP req/s | p99 ms | Memory/backend | Contracts |
| --- | --- | ---: | ---: | ---: | ---: | --- | --- |
| **Lyn** | measured | 146 | 111 | 25184.9 | 0.872 | ARC + C99 | requires / ensures / invariant / old |
| **Rust** | rustc/cargo absent | n/a | 300-2000 baseline | n/a | n/a | borrow checker + LLVM | external crates/macros |
| **Go** | go absent | n/a | 2000-8000 baseline | n/a | n/a | tracing GC + native backend | none |
| **C++20** | measured | 78 | 16 | 31382.0 | 2.115 | RAII/manual + GCC/LLVM | none until C++26 |
| **Zig** | zig absent | n/a | 100-1000 baseline | n/a | n/a | explicit allocators + LLVM | none |
| **Anthropic Rattle** | research preview absent | n/a | research artifact | n/a | n/a | AnTT dependent types -> x86 | dependent-type proofs |

HTTP server build: Lyn 105ms/111KB, C 58ms/16KB, C++ 474ms/18KB.

## Cited baselines (not measured here)

- Rust: rustc uses MIR + LLVM, borrow checking and monomorphization; the
  toolchain is large (>500 MB installed) and binary size depends on std
  and allocator. <https://www.rust-lang.org/>
- Go: tracing GC, fast package-at-a-time compilation, static binaries
  usually 2-8 MB. <https://go.dev/doc/>
- C++20: RAII/manual memory and heavy template/header compilation;
  contracts are standardized for C++26, not C++20.
  <https://en.cppreference.com/w/cpp/language/contracts>
- Zig: explicit allocators, comptime, small toolchain and fast C interop;
  no built-in ARC or contract verifier. <https://ziglang.org/documentation/master/>
- Anthropic Rattle: research-preview systems language with AnTT
  dependent-type verification down to x86; not packaged as a general
  production full-stack toolchain. <https://www.anthropic.com/research>

> Rust, Go, Zig and Anthropic Rattle are not present on this host. Their
> rows cite architectural/ecosystem baselines and are not measurements.
