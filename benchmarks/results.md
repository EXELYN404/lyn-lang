# Lyn empirical benchmarks

Generated: 2026-12-20T06:08:29Z

- CPU: AMD EPYC 9B14 (4 cores)
- Lyn: lyn 1.0.2 (C11, ARC, contract-verified)
- C: cc (Debian 14.2.0-19) 14.2.0
- C++: g++ (Debian 14.2.0-19) 14.2.0
- Workload: recursive fib(32), release build, median of 3 runs
- HTTP: 5000 keep-alive requests over 50 connections, minimal "ok" handler
- Toolchains absent on this machine: rustc cargo go zig rattle (not measured; see README for cited baselines)

| Language | Compile ms | Peak compile RSS MB | Binary KB | fib(32) ms | HTTP req/s | HTTP p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Lyn | 120 | 26 | 99 | 9 | 25290.1 | 0.447 |
| C (gcc -O2) | 61 | 26 | 16 | 4 | 37338.2 | 1.539 |
| C++ (g++ -O2) | 76 | 28 | 16 | 4 | 37642.5 | 1.646 |

## Six-language comparison

| Language | Status on this host | Compile ms | Binary KB | HTTP req/s | p99 ms | Contracts |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| **Lyn** | measured | 120 | 99 | 25290.1 | 0.447 | requires / ensures / invariant / old |
| C (gcc) | measured | 61 | 16 | 37338.2 | 1.539 | none |
| C++20 | measured | 76 | 16 | 37642.5 | 1.646 | none until C++26 |
| Rust | toolchain absent | n/a | 300-2000 typical | n/a | n/a | external crates / macros |
| Go | toolchain absent | n/a | 2000-8000 typical | n/a | n/a | none |
| Zig | toolchain absent | n/a | 100-1000 typical | n/a | n/a | none |
| Anthropic Rattle | research preview absent | n/a | research artifact | n/a | n/a | dependent types / AnTT proofs |

HTTP server build: Lyn 101ms/95KB, C 58ms/16KB, C++ 450ms/18KB.

> Rust, Go, Zig and Anthropic Rattle are not present on this host.
> Their architectural/ecosystem baselines are cited in README.md and are not
> presented as measurements from this machine.
