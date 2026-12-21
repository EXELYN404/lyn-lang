# Contract verification card

<p align="center">
  <img src="../assets/lyn-contract-card.png" alt="Lyn v1.3.0 contract verification card showing a policy gate, requires and ensures clauses, and kernel audit output" width="100%">
</p>

This card is a visual summary of Lyn's contract model: invariants on data,
preconditions and postconditions on functions, a fail-closed policy gate, and
machine-readable verification output.

The image is available as a 2400 × 1256 PNG and as an editable SVG:

- [PNG preview](../assets/lyn-contract-card.png)
- [SVG source](../assets/lyn-contract-card.svg)

## What the card shows

| Area | Detail |
| --- | --- |
| Source pane | `policy_gate.lyn`, a compact admission gate with a `Ticket` struct, `requires` / `ensures` clauses, a path-escape guard, `Result` matching, and a C FFI boundary |
| Struct invariants | `id != ""` and `limit > 0` are checked when a `Ticket` is constructed and whenever a field is assigned |
| Preconditions | `ticket.id != ""` and `path.starts_with("/api/")` are caller obligations |
| Postcondition | `result.is_ok() || result.is_err()` documents the returned `Result<bool>` |
| Policy output | A path escape to `/etc/passwd` is denied before the request reaches the handler |
| Audit output | `lyn verify --ai-json`, ledger checks, SIGKILL recovery, and mission-queue telemetry from the deterministic kernel |
| Tamper signal | `ledger.tampered` reports `broken_at: 3`; the final audit result is `PASS` because the corrupted entry is detected and isolated |

The left pane is an excerpt that illustrates the shape of a contract-verified
handler. It is not presented as a standalone program. The right pane records
the corresponding verification and audit evidence.

## Contract clauses

| Clause | Role |
| --- | --- |
| `requires` | Caller obligation. The verifier checks it where the call is visible. |
| `ensures` | Callee obligation. `result` names the return value. |
| `old(expr)` | Re-reads a parameter or module global as it was on function entry. |
| `invariant` | Struct predicate over fields, checked after construction and field assignment. |

These clauses are part of the type system, not comments or a separate
specification file. See the [contracts section](../README.md#contracts) and the
[language specification](../SPEC.md) for the complete rules.

## Run the verifier

```sh
lyn verify src/main.lyn
lyn verify src/main.lyn --ai-json
lyn verify src/main.lyn --prove
```

`--ai-json` returns a stable object with a status, diagnostics, source
locations, and hints. The format is shared by `lyn verify`, `lyn build`, and
runtime contract failures when `LYN_AI_JSON=1` is set. See
[structured diagnostics](../README.md#diagnostics).

## Asset details

- Dimensions: 2400 × 1256 px, 1.91:1
- Format: PNG preview plus SVG source
- Logo: the official `assets/logo.svg` mark from this repository
- Palette: monochrome obsidian, with color reserved for the Lyn mark and syntax tokens
- Typography: DejaVu Sans and DejaVu Sans Mono

## Related documentation

- [Contracts](../README.md#contracts)
- [Theorem proving](../README.md#proving)
- [Structured diagnostics](../README.md#diagnostics)
- [Language specification](../SPEC.md)
