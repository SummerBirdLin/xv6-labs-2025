#!/usr/bin/env python3
"""Sweep the buffer-cache policies: build each variant, run cachebench
several times, and write aggregated results to docs/ai-lab/results/.

Usage: python3 docs/ai-lab/sweep.py [rounds]

For each policy the kernel is rebuilt with -DBCACHE_POLICY=N, fs.img is
regenerated from the same UPROGS/UEXTRA set, and QEMU runs cachebench.
Each round is a fresh boot so cross-boot variance is included.

Outputs:
  docs/ai-lab/results/<policy>-r<i>.json   per-round raw results
  docs/ai-lab/results/summary.json         medians and derived metrics
"""
import json
import os
import re
import statistics
import subprocess
import sys
import time

import pexpect

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
OUT = os.path.join(ROOT, "docs/ai-lab/results")
ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")
RESULT_RE = re.compile(
    r"RESULT W(\d) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)")

POLICIES = [
    ("lru", 0, {}),
    ("sieve", 1, {}),
    ("s3fifo10", 2, {"BCACHE_SMALL_PCT": "10"}),
    ("s3fifo20", 2, {"BCACHE_SMALL_PCT": "20"}),
]


def sh(cmd, **kw):
    r = subprocess.run(cmd, cwd=ROOT, shell=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if r.returncode != 0:
        print(r.stdout.decode("utf-8", "replace")[-4000:])
        raise RuntimeError("command failed: " + cmd)


def build(policy_id, defines):
    d = f"-DBCACHE_POLICY={policy_id}"
    for k, v in defines.items():
        d += f" -D{k}={v}"
    sh(f"make clean >/dev/null")
    sh(f"make -j4 EXTRAFLAG='{d}'")
    sh("make fs.img >/dev/null")


def run_once(label, timeout=300):
    child = pexpect.spawn("make", ["-s", "--no-print-directory", "qemu-fs"],
                          cwd=ROOT, timeout=timeout, encoding=None,
                          codec_errors="replace")
    raw = bytearray()
    try:
        child.expect(rb"init: starting sh", timeout=150)
        time.sleep(1.5)
        child.sendline("cachebench")
        end = time.time() + timeout
        while time.time() < end:
            try:
                raw.extend(child.read_nonblocking(size=4096, timeout=1.0))
            except pexpect.TIMEOUT:
                pass
            if b"cachebench: done" in raw:
                break
    finally:
        try:
            child.sendcontrol("a")
            child.send("x")
        except Exception:
            pass
        time.sleep(0.3)
        child.close(force=True)

    text = ANSI.sub(b"", bytes(raw)).decode("utf-8", "replace")
    results = []
    for line in text.splitlines():
        m = RESULT_RE.match(line.strip())
        if m:
            results.append(dict(
                workload=int(m.group(1)), ops=int(m.group(2)),
                hits=int(m.group(3)), misses=int(m.group(4)),
                disk_reads=int(m.group(5)), disk_writes=int(m.group(6)),
                lock_tas=int(m.group(7)), us=int(m.group(8))))
    if len(results) != 4:
        print(text[-3000:])
        raise RuntimeError(f"{label}: expected 4 workloads, got {len(results)}")
    return results


def main():
    rounds = int(sys.argv[1]) if len(sys.argv) > 1 else 5
    os.makedirs(OUT, exist_ok=True)
    summary = {}

    for name, pid, defines in POLICIES:
        print(f"=== {name} ===", file=sys.stderr)
        build(pid, defines)
        all_rounds = []
        for i in range(rounds):
            r = run_once(f"{name}-r{i}")
            all_rounds.append(r)
            print(f"  round {i+1}/{rounds}: " +
                  " ".join(f"W{x['workload']}={x['hits']*100//(x['hits']+x['misses'])}%"
                           for x in r), file=sys.stderr)
            with open(os.path.join(OUT, f"{name}-r{i}.json"), "w") as f:
                json.dump(r, f, indent=2)
        summary[name] = all_rounds

    # aggregate: median per workload per metric
    agg = {}
    for name, rounds_data in summary.items():
        per_w = {}
        for w in (1, 2, 3, 4):
            vals = [r[w - 1] for r in rounds_data]
            per_w[w] = {
                "ops": vals[0]["ops"],
                "hits": int(statistics.median(v["hits"] for v in vals)),
                "misses": int(statistics.median(v["misses"] for v in vals)),
                "disk_reads": int(statistics.median(v["disk_reads"] for v in vals)),
                "lock_tas": int(statistics.median(v["lock_tas"] for v in vals)),
                "us": int(statistics.median(v["us"] for v in vals)),
                "hit_pct": round(100.0 * statistics.median(
                    v["hits"] / (v["hits"] + v["misses"]) for v in vals), 2),
            }
        agg[name] = per_w

    path = os.path.join(OUT, "summary.json")
    with open(path, "w") as f:
        json.dump(agg, f, indent=2)
    print(f"\nwrote {path}", file=sys.stderr)
    for name, per_w in agg.items():
        print(f"{name:10s} " + "  ".join(
            f"W{w}={per_w[w]['hit_pct']:5.1f}% ({per_w[w]['disk_reads']:5d} reads)"
            for w in (1, 2, 3, 4)))


if __name__ == "__main__":
    main()
