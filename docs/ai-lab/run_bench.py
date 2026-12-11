#!/usr/bin/env python3
"""Drive cachebench inside QEMU for a build of a given cache policy.

Usage:  python3 run_bench.py <label> [timeout_s]

Boots xv6 via `make qemu-fs` on a pseudo-terminal, runs `cachebench`
at the shell prompt, collects RESULT lines, writes JSON to
docs/ai-lab/results/<label>.json.
"""
import json
import os
import re
import sys
import time

import pexpect

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "../.."))
OUT = os.path.join(ROOT, "docs/ai-lab/results")
ANSI = re.compile(rb"\x1b\[[0-9;]*[A-Za-z]")


def main():
    label = sys.argv[1]
    timeout = int(sys.argv[2]) if len(sys.argv) > 2 else 300
    os.makedirs(OUT, exist_ok=True)

    print(f"[bench] booting qemu for label={label}", file=sys.stderr)
    child = pexpect.spawn("make", ["-s", "--no-print-directory", "qemu-fs"],
                          cwd=ROOT, timeout=timeout, encoding=None,
                          codec_errors="replace")
    raw = bytearray()

    def drain(seconds):
        end = time.time() + seconds
        while time.time() < end:
            try:
                raw.extend(child.read_nonblocking(size=4096, timeout=0.2))
            except pexpect.TIMEOUT:
                pass
            except pexpect.EOF:
                return False
        return True

    try:
        # Wait for xv6 to boot and for the shell to accept the command.
        child.expect(rb"init: starting sh", timeout=120)
        time.sleep(1.0)
        drain(0.3)

        # Run the benchmark exactly once.  The shell echoes the command
        # and the program prints a definite terminator, so use those as
        # the synchronization points rather than a bare "$ " prompt
        # (which appears in the echo of the command itself).
        child.sendline("cachebench")
        child.expect(rb"cachebench: verified", timeout=60)
        raw.extend(child.before or b"")
        child.expect(rb"cachebench: done", timeout=timeout)
        raw.extend(child.before or b"")
        drain(1.0)
        raw.extend(child.before or b"")
    except Exception as e:
        print(f"[bench] error: {type(e).__name__}: {e}", file=sys.stderr)
        try:
            raw.extend(child.before or b"")
            drain(0.5)
        except Exception:
            pass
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
        m = re.match(r"RESULT W(\d) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)",
                     line.strip())
        if m:
            results.append(dict(
                workload=int(m.group(1)), ops=int(m.group(2)),
                hits=int(m.group(3)), misses=int(m.group(4)),
                disk_reads=int(m.group(5)), disk_writes=int(m.group(6)),
                lock_tas=int(m.group(7)), us=int(m.group(8))))

    payload = {"label": label, "raw": text[-12000:], "results": results}
    path = os.path.join(OUT, f"{label}.json")
    with open(path, "w") as f:
        json.dump(payload, f, indent=2)

    print(f"[bench] wrote {path} ({len(results)} workloads)", file=sys.stderr)
    for r in results:
        print(r)
    if not results:
        print("[bench] WARNING: no RESULT lines; see raw in JSON", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
