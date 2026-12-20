#!/usr/bin/env python3
"""Run a command and print elapsed milliseconds and peak child RSS in KB."""
import json
import resource
import subprocess
import sys
import time

started = time.perf_counter()
proc = subprocess.run(sys.argv[1:], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
elapsed_ms = (time.perf_counter() - started) * 1000.0
rss_kb = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
print(json.dumps({"rc": proc.returncode, "ms": round(elapsed_ms), "rss_kb": rss_kb}))
