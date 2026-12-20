# Lyn empirical benchmarks

Generated: 2026-12-20T01:33:21Z

- CPU: AMD EPYC 9B14 (4 cores)
- Lyn: lyn 1.0.0 (C11, ARC, contract-verified)
- C: cc (Debian 14.2.0-19) 14.2.0
- C++: g++ (Debian 14.2.0-19) 14.2.0
- Workload: recursive fib(32), release build, median of 3 runs
- HTTP: 5000 keep-alive requests over 50 connections, minimal "ok" handler
- Toolchains absent on this machine: rustc cargo go zig rattle (not measured; see README for cited baselines)

| Language | Compile ms | Peak compile RSS MB | Binary KB | fib(32) ms | HTTP req/s | HTTP p99 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Lyn | 77 | 27 | 87 | 4 | 16676.6 | 1.027 |
| C (gcc -O2) | 64 | 26 | 16 | 4 | 21977.9 | 2.83 |
| C++ (g++ -O2) | 75 | 28 | 16 | 4 | 21710.7 | 2.549 |

HTTP server build: Lyn 58ms/87KB, C 58ms/16KB, C++ 450ms/18KB.

> Rust, Go, Zig and Anthropic Rattle are not installed in this environment.
> Their architectural/ecosystem baselines are cited in README.md and are not
> presented as measurements from this machine.
