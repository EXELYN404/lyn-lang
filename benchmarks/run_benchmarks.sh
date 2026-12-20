#!/bin/sh
# Empirical compiler/runtime/HTTP benchmark for the languages available on this
# machine. Missing toolchains are reported explicitly instead of invented.
set -eu

cd "$(dirname "$0")/.."
ROOT=$(pwd)
TMP="$ROOT/benchmarks/.tmp"
OUT="$ROOT/benchmarks/results.md"
rm -rf "$TMP"
mkdir -p "$TMP"

measure_json() { python3 "$ROOT/benchmarks/measure.py" "$@"; }
field() { python3 -c 'import json,sys; print(json.load(sys.stdin)[sys.argv[1]])' "$1"; }

median3() {
    # $1 = command; prints "median_ms median_rss_kb"
    i=1
    ms_file="$TMP/ms.$$"
    rss_file="$TMP/rss.$$"
    : >"$ms_file"
    : >"$rss_file"
    while [ "$i" -le 3 ]; do
        json=$(measure_json "$@")
        echo "$json" | field ms >>"$ms_file"
        echo "$json" | field rss_kb >>"$rss_file"
        i=$((i + 1))
    done
    ms=$(sort -n "$ms_file" | sed -n '2p')
    rss=$(sort -n "$rss_file" | sed -n '2p')
    rm -f "$ms_file" "$rss_file"
    echo "$ms $rss"
}

size_kb() {
    bytes=$(stat -c%s "$1" 2>/dev/null || stat -f%z "$1")
    awk -v b="$bytes" 'BEGIN { printf "%.0f", b / 1024 }'
}

lyn_version=$(./lyn version 2>/dev/null | head -1 | tr -d '\n')
cc_version=$(${CC:-cc} --version 2>/dev/null | head -1)
cxx=${CXX:-g++}
cxx_version=$($cxx --version 2>/dev/null | head -1)
cpu=$(awk -F: '/model name/ { gsub(/^ +/, "", $2); print $2; exit }' /proc/cpuinfo 2>/dev/null || echo unknown)
cores=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)

echo "benchmarking on $cores cores: $cpu"
echo "lyn: $lyn_version"
echo "cc : $cc_version"

# ---- compute workload: fib(32) -------------------------------------------
lyn_compile=$(median3 ./lyn build benchmarks/workload.lyn -o "$TMP/workload_lyn" --release)
lyn_ms=$(echo "$lyn_compile" | awk '{print $1}')
lyn_rss=$(echo "$lyn_compile" | awk '{print $2}')
lyn_run=$(median3 "$TMP/workload_lyn")
lyn_run_ms=$(echo "$lyn_run" | awk '{print $1}')
lyn_size=$(size_kb "$TMP/workload_lyn")

cc_compile=$(median3 "${CC:-cc}" -O2 benchmarks/workload.c -o "$TMP/workload_c")
c_ms=$(echo "$cc_compile" | awk '{print $1}')
c_rss=$(echo "$cc_compile" | awk '{print $2}')
c_run=$(median3 "$TMP/workload_c")
c_run_ms=$(echo "$c_run" | awk '{print $1}')
c_size=$(size_kb "$TMP/workload_c")

cxx_compile=$(median3 "$cxx" -O2 -std=c++20 benchmarks/workload.cpp -o "$TMP/workload_cpp")
cpp_ms=$(echo "$cxx_compile" | awk '{print $1}')
cpp_rss=$(echo "$cxx_compile" | awk '{print $2}')
cpp_run=$(median3 "$TMP/workload_cpp")
cpp_run_ms=$(echo "$cpp_run" | awk '{print $1}')
cpp_size=$(size_kb "$TMP/workload_cpp")

# ---- HTTP: 5000 keep-alive requests, 50 connections -----------------------
http_load() {
    bin="$1"
    port="$2"
    name="$3"
    if [ "$name" = "lyn" ]; then
        BENCH_PORT="$port" "$bin" >"$TMP/$name.http.log" 2>&1 &
    else
        "$bin" "$port" >"$TMP/$name.http.log" 2>&1 &
    fi
    pid=$!
    ready=0
    i=0
    while [ "$i" -lt 100 ]; do
        if curl -s -o /dev/null "http://127.0.0.1:$port/"; then ready=1; break; fi
        i=$((i + 1))
        sleep 0.05
    done
    if [ "$ready" -eq 0 ]; then
        kill "$pid" 2>/dev/null || true
        echo '{"req_per_sec": 0, "p99_ms": 0}'
        return
    fi
    python3 benchmarks/http_load.py "$port" 500 50 >/dev/null
    : >"$TMP/loads"
    i=0
    while [ "$i" -lt 3 ]; do
        python3 benchmarks/http_load.py "$port" 5000 50 >>"$TMP/loads"
        i=$((i + 1))
    done
    python3 - "$TMP/loads" <<'PYLOAD'
import json, sys
rows = sorted((json.loads(line) for line in open(sys.argv[1])),
              key=lambda row: row["req_per_sec"])
print(json.dumps(rows[1]))
PYLOAD
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
}

lyn_http_build=$(median3 ./lyn build benchmarks/http_lyn.lyn -o "$TMP/http_lyn" --release)
lyn_http_ms=$(echo "$lyn_http_build" | awk '{print $1}')
lyn_http_rss=$(echo "$lyn_http_build" | awk '{print $2}')
lyn_http_size=$(size_kb "$TMP/http_lyn")
lyn_http=$(http_load "$TMP/http_lyn" 18080 lyn)

c_http_build=$(median3 "${CC:-cc}" -O2 -pthread benchmarks/http_c.c -o "$TMP/http_c")
c_http_ms=$(echo "$c_http_build" | awk '{print $1}')
c_http_rss=$(echo "$c_http_build" | awk '{print $2}')
c_http_size=$(size_kb "$TMP/http_c")
c_http=$(http_load "$TMP/http_c" 18081 c)

cpp_http_build=$(median3 "$cxx" -O2 -std=c++20 -pthread benchmarks/http_cpp.cpp -o "$TMP/http_cpp")
cpp_http_ms=$(echo "$cpp_http_build" | awk '{print $1}')
cpp_http_rss=$(echo "$cpp_http_build" | awk '{print $2}')
cpp_http_size=$(size_kb "$TMP/http_cpp")
cpp_http=$(http_load "$TMP/http_cpp" 18082 cpp)

get() { echo "$1" | field "$2"; }
lyn_rps=$(get "$lyn_http" req_per_sec)
lyn_p99=$(get "$lyn_http" p99_ms)
c_rps=$(get "$c_http" req_per_sec)
c_p99=$(get "$c_http" p99_ms)
cpp_rps=$(get "$cpp_http" req_per_sec)
cpp_p99=$(get "$cpp_http" p99_ms)

absent=""
for tool in rustc cargo go zig rattle; do
    command -v "$tool" >/dev/null 2>&1 || absent="$absent $tool"
done

{
    echo "# Lyn empirical benchmarks"
    echo
    echo "Generated: $(date -u '+%Y-%m-%dT%H:%M:%SZ')"
    echo
    echo "- CPU: $cpu ($cores cores)"
    echo "- Lyn: $lyn_version"
    echo "- C: $cc_version"
    echo "- C++: $cxx_version"
    echo "- Workload: recursive fib(32), release build, median of 3 runs"
    echo "- HTTP: 5000 keep-alive requests over 50 connections, minimal \"ok\" handler"
    [ -n "$absent" ] && echo "- Toolchains absent on this machine:$absent (not measured; see README for cited baselines)"
    echo
    echo "| Language | Compile ms | Peak compile RSS MB | Binary KB | fib(32) ms | HTTP req/s | HTTP p99 ms |"
    echo "| --- | ---: | ---: | ---: | ---: | ---: | ---: |"
    echo "| Lyn | $lyn_ms | $((lyn_rss / 1024)) | $lyn_size | $lyn_run_ms | $lyn_rps | $lyn_p99 |"
    echo "| C (gcc -O2) | $c_ms | $((c_rss / 1024)) | $c_size | $c_run_ms | $c_rps | $c_p99 |"
    echo "| C++ (g++ -O2) | $cpp_ms | $((cpp_rss / 1024)) | $cpp_size | $cpp_run_ms | $cpp_rps | $cpp_p99 |"
    echo
    echo "## Six-language comparison"
    echo
    echo "| Language | Host status | Compile ms | Binary KB | HTTP req/s | p99 ms | Memory/backend | Contracts |"
    echo "| --- | --- | ---: | ---: | ---: | ---: | --- | --- |"
    echo "| **Lyn** | measured | $lyn_ms | $lyn_size | $lyn_rps | $lyn_p99 | ARC + C99 | requires / ensures / invariant / old |"
    echo "| **Rust** | rustc/cargo absent | n/a | 300-2000 baseline | n/a | n/a | borrow checker + LLVM | external crates/macros |"
    echo "| **Go** | go absent | n/a | 2000-8000 baseline | n/a | n/a | tracing GC + native backend | none |"
    echo "| **C++20** | measured | $cpp_ms | $cpp_size | $cpp_rps | $cpp_p99 | RAII/manual + GCC/LLVM | none until C++26 |"
    echo "| **Zig** | zig absent | n/a | 100-1000 baseline | n/a | n/a | explicit allocators + LLVM | none |"
    echo "| **Anthropic Rattle** | research preview absent | n/a | research artifact | n/a | n/a | AnTT dependent types -> x86 | dependent-type proofs |"
    echo
    echo "HTTP server build: Lyn ${lyn_http_ms}ms/${lyn_http_size}KB, C ${c_http_ms}ms/${c_http_size}KB, C++ ${cpp_http_ms}ms/${cpp_http_size}KB."
    echo
    echo "## Cited baselines (not measured here)"
    echo
    echo "- Rust: rustc uses MIR + LLVM, borrow checking and monomorphization; the"
    echo "  toolchain is large (>500 MB installed) and binary size depends on std"
    echo "  and allocator. <https://www.rust-lang.org/>"
    echo "- Go: tracing GC, fast package-at-a-time compilation, static binaries"
    echo "  usually 2-8 MB. <https://go.dev/doc/>"
    echo "- C++20: RAII/manual memory and heavy template/header compilation;"
    echo "  contracts are standardized for C++26, not C++20."
    echo "  <https://en.cppreference.com/w/cpp/language/contracts>"
    echo "- Zig: explicit allocators, comptime, small toolchain and fast C interop;"
    echo "  no built-in ARC or contract verifier. <https://ziglang.org/documentation/master/>"
    echo "- Anthropic Rattle: research-preview systems language with AnTT"
    echo "  dependent-type verification down to x86; not packaged as a general"
    echo "  production full-stack toolchain. <https://www.anthropic.com/research>"
    echo
    echo "> Rust, Go, Zig and Anthropic Rattle are not present on this host. Their"
    echo "> rows cite architectural/ecosystem baselines and are not measurements."
} >"$OUT"

cat "$OUT"
rm -rf "$TMP"
