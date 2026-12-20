#!/usr/bin/env python3
"""Concurrent load test for Exelyn Agent Cloud.

Each virtual user signs up, creates an agent, issues a key and runs the agent
several times, then verifies its own credit balance. Any cross-account leak,
lost update or crash fails the run.
"""
import concurrent.futures as cf
import json
import sys
import time
import urllib.error
import urllib.request

BASE = (sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:8080").rstrip("/")
USERS = int(sys.argv[2] if len(sys.argv) > 2 else "32")
RUNS = 4


def req(method, path, body=None, token=None):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, method=method)
    r.add_header("Content-Type", "application/json")
    if token:
        r.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(r, timeout=20) as resp:
            return resp.status, json.loads(resp.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read() or b"{}")


def virtual_user(i, stamp):
    email = f"load{stamp}-{i}@exelyn.dev"
    st, out = req("POST", "/api/auth/signup", {"email": email, "password": "load-test-pass", "name": f"Load {i}"})
    if st != 201:
        return f"user {i}: signup {st}"
    tok = out["token"]
    st, agent = req("POST", "/api/agents", {"name": f"Agent {i}", "model": "lyn-verify-1"}, token=tok)
    if st != 201:
        return f"user {i}: create agent {st}"
    st, key = req("POST", "/api/keys", {"label": f"k{i}", "quota": 1000}, token=tok)
    if st != 201:
        return f"user {i}: issue key {st}"
    for _ in range(RUNS):
        st, run = req("POST", f"/api/agents/{agent['id']}/run", {}, token=tok)
        if st != 200 or run.get("status") != "verified":
            return f"user {i}: run {st} {run}"
    st, bal = req("GET", "/api/credits", token=tok)
    if bal.get("balance") != 100 - 5 * RUNS:
        return f"user {i}: balance {bal.get('balance')} != {100 - 5 * RUNS}"
    st, logs = req("GET", "/api/logs", token=tok)
    if len(logs.get("logs", [])) != RUNS:
        return f"user {i}: saw {len(logs.get('logs', []))} logs, expected {RUNS}"
    if any(l.get("owner") != out["user"]["id"] for l in logs["logs"]):
        return f"user {i}: foreign log visible"
    return None


def main():
    stamp = str(int(time.time() * 1000))
    t0 = time.time()
    errors = []
    with cf.ThreadPoolExecutor(max_workers=USERS) as ex:
        for res in ex.map(lambda i: virtual_user(i, stamp), range(USERS)):
            if res:
                errors.append(res)
    dt = time.time() - t0
    total_runs = USERS * (RUNS + 1)
    print(f"users        : {USERS}")
    print(f"api calls    : ~{USERS * (RUNS + 7)}")
    print(f"agent runs   : {total_runs}")
    print(f"elapsed      : {dt:.2f}s")
    print(f"failed users : {len(errors)}")
    for e in errors[:10]:
        print("  " + e)
    st, health = req("GET", "/health")
    print(f"server alive : {health.get('status')} users={health.get('users')}")
    return 1 if errors or health.get("status") != "ok" else 0


if __name__ == "__main__":
    sys.exit(main())
