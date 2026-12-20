# Enterprise hardening audits

These are the reproducible audits used for the v1.0 reliability, security,
endurance, and portability review. Each script writes machine-readable results
next to itself and exits non-zero on any failure.

| Audit | Command | Result |
| --- | --- | --- |
| Compiler fuzz | `python3 tests/enterprise/fuzz_test.py` | 615 adversarial inputs, 0 crashes/hangs, 585 valid diagnostics |
| Strict C99 / ASan | `python3 tests/enterprise/strict_compiler_test.py` | compiler, 7 runtime objects and 2 generated programs warning-free; ASan+UBSan clean |
| HTTP/JSON fuzz | `python3 tests/enterprise/http_json_fuzz_test.py` | 201 requests, malformed/oversized/pipelined traffic, 0 failures |
| WAL crash recovery | `python3 tests/enterprise/db_crash_recovery_test.py` | clean, garbage, partial, truncated, corrupt and SIGKILL cases recover a valid prefix |
| Endurance soak | `python3 tests/enterprise/endurance_test.py --seconds 20 --threads 8` | 147,950 requests, 7,397 req/s, p99 2.687 ms, stable RSS, 0 errors |

## Measured results

Environment: Debian x86_64, GCC 14.2.0, release build.

| Metric | Value |
| --- | ---: |
| Fuzz cases | 615 |
| Fuzz verify diagnostics | 585 / 615 |
| Max fuzz verify | 10.27 ms |
| Max fuzz build | 59.89 ms |
| Strict runtime objects | 7 |
| Strict generated objects | 2 |
| Cloud generated C | 203,513 bytes |
| Cloud generated object | 170,104 bytes |
| HTTP fuzz requests | 201 |
| HTTP fuzz failures | 0 |
| HTTP fuzz p99 | 0.658 ms |
| Rate-limit burst / overflow | 30 × 200 / 50 × 429 |
| WAL scenarios | 8 |
| WAL max reopen | 125.7 ms |
| Soak requests | 147,950 |
| Soak throughput | 7,397.5 req/s |
| Soak p99 / max | 2.687 / 7.442 ms |
| Soak RSS start / end | 2,088 / 2,088 KB |
| Soak errors | 0 |

## What the audits cover

**Compiler fuzz** generates random and adversarial source files and checks that
`lyn verify`/`lyn build` never crash or hang. Every rejected input must produce a
structured diagnostic; every accepted input must compile.

**Strict C99** builds the compiler with `-std=c11 -pedantic -Wall -Wextra
-Werror`, every runtime translation unit with the equivalent C99 flags, and the
generated C for the full SaaS and a capturing-closure program. It also runs an
ASan+UBSan binary with leak detection enabled.

**HTTP/JSON fuzz** exercises the request parser with valid and invalid JSON,
deep nesting, random bytes, duplicate `Content-Length`, `Transfer-Encoding`,
oversized headers and bodies, truncated bodies, slow writes, pipelined requests,
concurrent load, and the per-IP token bucket. The server is built with ASan and
UBSan for this audit.

**WAL crash recovery** opens a sanitizer-instrumented probe after clean writes,
garbage tails, partial JSON records, truncated records, corrupt middle records,
empty/invalid WALs, and a `SIGKILL` during a write burst. Reopen must preserve a
consistent prefix and never abort.

**Endurance** keeps eight keep-alive clients busy against a release HTTP server
and samples `VmRSS` every 250 ms. The audit fails on request errors, server
death, sanitizer diagnostics, or more than 32 MB of RSS growth.

## Notes

- The soak is accelerated. It is not a literal 24-hour run; the same script can
  be run with `--seconds 86400` on a dedicated host.
- `tests/enterprise/http_fuzz_server.lyn` and `db_crash_probe.lyn` are test
  fixtures, not part of the installed standard library.
- Results are generated on the host that runs the scripts. Compare against the
  JSON files in this directory, not against another machine's absolute numbers.
