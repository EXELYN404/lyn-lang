#!/usr/bin/env python3
"""End-to-end test for Exelyn Agent Cloud.

Covers the full product path against a live binary:
  signup -> login -> create agent -> issue key -> run (contract-verified
  credit deduction) -> top-up -> stats/logs -> SSE stream -> SPA routes.

Usage: python3 tests/e2e.py [base_url]
Exit code 0 means every assertion passed.
"""
import json
import sys
import time
import urllib.error
import urllib.request

BASE = (sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8080").rstrip("/")
PASS, FAIL = [], []


def check(name, cond, detail=""):
    (PASS if cond else FAIL).append(name)
    print(("  ok   " if cond else "  FAIL ") + name + (("  " + detail) if detail and not cond else ""))


def req(method, path, body=None, token=None, raw=False):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, method=method)
    r.add_header("Content-Type", "application/json")
    if token:
        r.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(r, timeout=10) as resp:
            payload = resp.read()
            return resp.status, (payload if raw else json.loads(payload or b"{}"))
    except urllib.error.HTTPError as e:
        payload = e.read()
        try:
            return e.code, json.loads(payload or b"{}")
        except Exception:
            return e.code, {"raw": payload.decode("utf-8", "replace")}


def main():
    stamp = str(int(time.time() * 1000))
    email = f"agent{stamp}@exelyn.dev"
    pw = "correct-horse-battery"

    print("1. static routes")
    for path in ("/", "/app"):
        st, body = req("GET", path, raw=True)
        check(f"GET {path} -> 200", st == 200 and len(body) > 5000, f"status={st} bytes={len(body)}")
    st, health = req("GET", "/health")
    check("GET /health -> ok", st == 200 and health.get("status") == "ok")

    print("2. auth")
    st, out = req("POST", "/api/auth/signup", {"email": email, "password": pw, "name": "E2E Agent"})
    check("signup -> 201", st == 201, str(out)[:120])
    check("signup returns user object", isinstance(out.get("user"), dict) and out["user"].get("email") == email)
    check("signup grants 100 credits", out.get("user", {}).get("credits") == 100)
    token = out.get("token", "")
    check("session token is 48 chars", len(token) == 48, f"len={len(token)}")

    st, out = req("POST", "/api/auth/signup", {"email": email, "password": pw})
    check("duplicate signup -> 409", st == 409)
    st, out = req("POST", "/api/auth/signup", {"email": "nope", "password": pw})
    check("invalid email -> 400", st == 400)
    st, out = req("POST", "/api/auth/signup", {"email": "x" + email, "password": "short"})
    check("weak password -> 400", st == 400)

    st, out = req("POST", "/api/auth/login", {"email": email, "password": pw})
    check("login -> 200", st == 200 and "token" in out)
    token = out["token"]
    st, out = req("POST", "/api/auth/login", {"email": email, "password": "wrong-password"})
    check("bad password -> 401", st == 401)

    st, out = req("GET", "/api/me")
    check("unauthenticated /api/me -> 401", st == 401)
    st, me = req("GET", "/api/me", token=token)
    check("authenticated /api/me -> 200", st == 200 and me["user"]["email"] == email)

    print("3. agents")
    st, agent = req("POST", "/api/agents", {"name": "Contract Auditor", "model": "lyn-verify-1",
                                            "system_prompt": "prove every clause"}, token=token)
    check("create agent -> 201", st == 201 and agent.get("name") == "Contract Auditor", str(agent)[:120])
    aid = agent.get("id", "")
    st, out = req("POST", "/api/agents", {"name": ""}, token=token)
    check("empty agent name -> 400", st == 400)
    st, lst = req("GET", "/api/agents", token=token)
    check("list agents includes new agent", any(a["id"] == aid for a in lst.get("agents", [])))
    st, one = req("GET", f"/api/agents/{aid}", token=token)
    check("get agent -> 200", st == 200 and one.get("id") == aid)
    st, out = req("GET", "/api/agents/does-not-exist", token=token)
    check("missing agent -> 404", st == 404)

    print("4. api keys")
    st, key = req("POST", "/api/keys", {"label": "production", "quota": 2500}, token=token)
    check("issue key -> 201", st == 201 and key.get("key", "").startswith("lyn_sk_"), str(key)[:120])
    check("key carries quota", key.get("quota") == 2500)
    st, keys = req("GET", "/api/keys", token=token)
    check("key list masks the secret", all(len(k.get("prefix", "")) <= 12 for k in keys.get("keys", [])))
    st, out = req("POST", "/api/keys", {"label": "bad", "quota": 999999}, token=token)
    check("quota above contract bound -> 400", st == 400)

    print("5. contract-verified runs and credits")
    st, before = req("GET", "/api/credits", token=token)
    check("credits endpoint -> 200", st == 200 and before.get("balance") == 100)
    st, run = req("POST", f"/api/agents/{aid}/run", {}, token=token)
    check("agent run -> 200 verified", st == 200 and run.get("status") == "verified", str(run)[:120])
    check("run deducted 5 credits", run.get("credits") == 95, f"got {run.get('credits')}")
    check("run returns proof hash", len(run.get("proof", "")) == 64)
    for i in range(3):
        req("POST", f"/api/agents/{aid}/run", {}, token=token)
    st, after = req("GET", "/api/credits", token=token)
    check("balance after 4 runs is 80", after.get("balance") == 80, f"got {after.get('balance')}")
    st, up = req("POST", "/api/credits/topup", {"amount": 500}, token=token)
    check("top-up -> 200", st == 200 and up.get("balance") == 580)
    st, out = req("POST", "/api/credits/topup", {"amount": -5}, token=token)
    check("negative top-up falls back to default", st == 200)

    print("6. metrics and logs")
    st, stats = req("GET", "/api/stats", token=token)
    check("stats verified_runs == 4", stats.get("verified_runs") == 4, str(stats))
    check("stats agents == 1", stats.get("agents") == 1)
    st, logs = req("GET", "/api/logs", token=token)
    check("logs contain the run entries", len(logs.get("logs", [])) >= 5)
    check("newest log first", logs["logs"][0].get("agent") == "billing")

    print("7. contract playground")
    st, ok = req("POST", "/api/playground", {"expr": "amount > 0 && balance >= amount",
                                             "amount": 120, "balance": 80})
    check("violated clause -> holds false", st == 200 and ok.get("holds") is False, str(ok))
    st, ok = req("POST", "/api/playground", {"expr": "amount > 0 && balance >= amount",
                                             "amount": 20, "balance": 80})
    check("satisfied clause -> holds true", ok.get("holds") is True, str(ok))
    st, ok = req("POST", "/api/playground", {"expr": "balance - amount >= 0 || balance > 1000",
                                             "amount": 120, "balance": 80})
    check("precedence/or works", ok.get("holds") is False and ok.get("value") == 0, str(ok))
    st, ok = req("POST", "/api/playground", {"expr": "(2 + 3) * 4 == 20", "amount": 0, "balance": 0})
    check("arithmetic clause holds", ok.get("holds") is True, str(ok))
    st, ok = req("POST", "/api/playground", {"expr": "amount >", "amount": 1, "balance": 1})
    check("malformed clause -> parse_error", ok.get("parse_error") is True, str(ok))

    print("8. server-sent events")
    data = urllib.request.urlopen(BASE + "/api/events?token=" + token, timeout=15).read().decode()
    lines = [l[6:] for l in data.splitlines() if l.startswith("data: ")]
    check("sse stream has 14 events", len(lines) == 14, f"got {len(lines)}")
    kinds = []
    for l in lines:
        try:
            kinds.append(json.loads(l).get("kind"))
        except Exception:
            kinds.append(None)
    check("sse ends with done", kinds[-1] == "done")
    check("sse carries contract proofs", kinds.count("ok") >= 5)

    print("9. isolation between accounts")
    st, other = req("POST", "/api/auth/signup", {"email": "other" + email, "password": pw})
    other_tok = other.get("token", "")
    st, out = req("GET", f"/api/agents/{aid}", token=other_tok)
    check("cross-account agent read -> 403", st == 403)
    st, out = req("GET", "/api/logs", token=other_tok)
    check("other account sees no logs", len(out.get("logs", [])) == 0)

    print("10. teardown")
    st, out = req("DELETE", f"/api/keys/{key['id']}", token=token)
    check("revoke key -> 200", st == 200)
    st, out = req("DELETE", f"/api/agents/{aid}", token=token)
    check("delete agent -> 200", st == 200)
    st, out = req("POST", "/api/auth/logout", {}, token=token)
    check("logout -> 200", st == 200)

    print()
    print(f"{len(PASS)} passed, {len(FAIL)} failed")
    if FAIL:
        print("failures: " + ", ".join(FAIL))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
