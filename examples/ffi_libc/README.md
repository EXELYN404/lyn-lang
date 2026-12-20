# C FFI example

This program calls libc and libm directly from Lyn. There are no glue C files:
`extern "C"` declarations become ABI aliases in the generated C, and
`@link("m")` adds the library to the final link command.

```sh
lyn run examples/ffi_libc/src/main.lyn
```

`cstr` is a borrowed NUL-terminated C string. A `str` argument is passed as
its backing buffer for the duration of the call. A `cstr` result can be copied
into an owned `str`. Contracts are checked by the generated wrapper before the
foreign call runs, so `strlen(null)` is rejected by `requires s != null`.

`ptr` is an opaque C pointer (`void *`) and `null` is its empty value. The
example allocates with `calloc`, checks `ptr_alloc=true`, and releases the
buffer with `free`, so the AddressSanitizer build is leak-free.
