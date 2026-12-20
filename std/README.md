# Lyn standard library

`std.*` modules are built into the compiler and runtime; importing them does not
read these files. This directory is installed to `$LYN_HOME/std` as an offline
reference for editors, agents and `lyn doc --ai`.

| Module | Import | Purpose |
| --- | --- | --- |
| io | `import std.io` | printing, stdin, args, env, exit |
| fs | `import std.fs` | files and directories |
| json | `import std.json` | JSON values and encoding |
| crypto | `import std.crypto` | SHA-256, HMAC, random tokens |
| db.sqlite | `import std.db.sqlite` | embedded JSON document store |
| net.http | `import std.net.http` | HTTP server, routes, rate limits |
| ai | `import std.ai` | tool schemas, validation, JSON repair |
