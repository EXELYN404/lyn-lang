# WebAssembly example

Build a portable WASI command with clang and wasi-libc:

```sh
lyn build examples/wasm_hello/src/main.lyn --target wasm32-wasi -o hello.wasm
lyn run examples/wasm_hello/src/main.lyn --target wasm32-wasi
```

The generated module exports `_start` and `__main_void`. `lyn run` uses `wasmtime`
when it is installed and otherwise runs the module through Node's WASI shim.
The WebAssembly target links the portable core runtime; HTTP, sockets, and the
native database engine remain native-only.

The portable core runtime includes `io.args()` and `io.env()`. C FFI is
native-only: a wasm build rejects `extern "C"` declarations instead of emitting
an ABI-mismatched module. `--emit-c out.c` writes the generated C99.
