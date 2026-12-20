<p align="center">
  <img src="../../assets/logo.svg" width="56" height="56" alt="Lyn">
</p>

# Exelyn Agent Cloud

![Landing](docs/landing.png)

A full-stack AI-agent SaaS written **100% in Lyn** — backend, contracts, data
layer and the embedded SPA — compiled into a single native binary.

```sh
lyn build examples/exelyn_agent_cloud/src/main.lyn -o dist/exelyn-agent-cloud --release
./dist/exelyn-agent-cloud          # http://localhost:8080  (PORT env overrides)
```

## What it is

| Layer | Implementation |
| --- | --- |
| HTTP server | `std.http` — thread pool, routing, path params, SSE, keep-alive |
| Persistence | `std.db` — WAL log + in-memory index, replayed on start-up |
| Auth | SHA-256 password hashing, 48-char bearer session tokens |
| Billing | contract-verified credit ledger (5 credits per verified run) |
| API keys | `lyn_sk_` + 64 hex chars, quota bound by contract |
| Frontend | monochrome Liquid Glass SPA embedded in the binary (`/`, `/app`) |

![Console](docs/console.png)

The server, routes, auth, ledger, SSE stream and the SPA markup all come out of
one 163 KB binary that links nothing but libc. Check it yourself:

```sh
LYN_KEEP_C=1 lyn build src/main.lyn -o /tmp/app --release   # prints the emitted C
ldd /tmp/app                                                 # libc only
```

## Contracts

Every business rule is a contract, so an invalid state cannot be constructed:

```lyn
fn charge_credits(balance: int, cost: int) -> Result<int>
    requires cost > 0
    requires balance >= cost
    ensures result >= 0
    ensures result == old(balance) - old(cost)
{ return ok(balance - cost) }

struct PgState {
    toks: List<str>
    pos: int = 0
    ok: bool = true
    invariant pos >= 0
}
```

Contracts are proof guards, not input validation. The handlers validate
untrusted input first (negative top-ups are clamped, over-quota key requests are
rejected with 400) so a client can never drive the process into a violated
precondition.

## API

| Method | Path | Notes |
| --- | --- | --- |
| `POST` | `/api/auth/signup` | email + password (≥ 8), grants 100 credits |
| `POST` | `/api/auth/login` | returns a bearer token |
| `POST` | `/api/auth/logout` | revokes the token |
| `GET` | `/api/me` | current user |
| `GET`/`POST` | `/api/agents` | list / create autonomous agents |
| `GET`/`DELETE` | `/api/agents/:id` | read / delete, 403 across accounts |
| `POST` | `/api/agents/:id/run` | contract-verified run, deducts 5 credits |
| `GET`/`POST` | `/api/keys` | list (masked) / issue `lyn_sk_…` |
| `DELETE` | `/api/keys/:id` | revoke |
| `GET` | `/api/credits` | balance |
| `POST` | `/api/credits/topup` | add credits |
| `GET` | `/api/stats` | per-account metrics for the dashboard |
| `GET` | `/api/logs` | verification log, newest first |
| `POST` | `/api/playground` | evaluates a `requires`/`ensures` clause |
| `GET` | `/api/events` | SSE stream of an agent proving code live |
| `GET` | `/health` | liveness |

## Tests

```sh
python3 tests/e2e.py  http://127.0.0.1:8080        # 47 end-to-end assertions
python3 tests/load.py http://127.0.0.1:8080 100    # 100 concurrent accounts
```

`e2e.py` walks signup → login → agent CRUD → key issue → contract-verified run →
credit ledger → stats/logs → playground → SSE → cross-account isolation →
teardown. `load.py` runs the same path from 100 parallel clients and checks every
balance and log set for lost updates or cross-account leakage.

Data lives in `data/exelyn.wal` and is replayed on start-up; delete the file to
start from an empty instance.
