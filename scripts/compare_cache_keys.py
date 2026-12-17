#!/usr/bin/env python3
"""Compare PBMC's two-sort baseline and single-sort residual cache keys."""

import argparse
import csv
import os
from pathlib import Path
import re
import signal
import subprocess
import tempfile
import time


def run(solver, instance, single_sort, profile, timeout, options):
    with tempfile.TemporaryDirectory(prefix="pbmc-cache-key-") as directory:
        rss = Path(directory) / "rss"
        command = ["/usr/bin/time", "-f", "%M", "-o", str(rss), str(solver),
                   "-heuristic=legacy", "-mode=0",
                   *options,
                   "-cache-key-single-sort" if single_sort else "-no-cache-key-single-sort",
                   "-cache-key-profile" if profile else "-no-cache-key-profile",
                   str(instance)]
        start = time.perf_counter()
        process = subprocess.Popen(command, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True,
                                   start_new_session=True)
        try:
            output, _ = process.communicate(timeout=timeout)
            status = "ok" if process.returncode == 0 else f"exit:{process.returncode}"
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            output, _ = process.communicate()
            status = "timeout"
        wall = time.perf_counter() - start
        count = re.search(r"^c s exact arb int (\d+)$", output, re.MULTILINE)
        if status == "ok" and count is None:
            status = "missing-count"
        stats = dict(re.findall(r"^c o (.*?)\s+=\s+(.*?)\s*$", output, re.MULTILINE))
        lookups = int(stats.get("Cache lookup", 0))
        hits = int(stats.get("Cache hit", 0))
        rss_lines = rss.read_text().strip().splitlines() if rss.exists() else []
        row = {
            "instance": str(instance), "mode": "single-sort" if single_sort else "two-sort",
            "profile": int(profile), "status": status,
            "count": count.group(1) if count else "", "wall_seconds": f"{wall:.9f}",
            "key_seconds": stats.get("Cache key time", "").removesuffix(" s"),
            "key_builds": stats.get("Cache key builds", ""),
            "template_requests": stats.get("Template request", ""),
            "lookups": lookups, "hits": hits,
            "hit_rate": f"{hits / lookups:.9f}" if lookups else "",
            "inserts": stats.get("Cache insert", ""),
            "limit_cleanups": stats.get("Cache limit cleanups", ""),
            "peak_rss_kb": rss_lines[-1] if rss_lines and rss_lines[-1].isdigit() else "",
        }
        if status != "ok":
            print(f"{instance.name} {row['mode']}: {status}\n{output[-1500:]}")
        return row


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--solver", required=True, type=Path, help="Use build/PBCSim-stats for detailed statistics.")
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--timeout", type=float, default=60)
    parser.add_argument("--no-profile", action="store_true",
                        help="disable key timers to measure ordinary solve time")
    parser.add_argument("--solver-option", action="append", default=[])
    parser.add_argument("instances", nargs="+", type=Path)
    args = parser.parse_args()
    if args.repeats < 1 or args.timeout <= 0:
        parser.error("repeats and timeout must be positive")
    args.out.parent.mkdir(parents=True, exist_ok=True)
    rows = []
    with args.out.open("w", newline="") as stream:
        writer = None
        for instance in args.instances:
            expected = None
            for repetition in range(args.repeats):
                # Alternate order to reduce systematic warm-cache bias.
                for single_sort in ((False, True) if repetition % 2 == 0 else (True, False)):
                    row = run(args.solver.resolve(), instance.resolve(), single_sort,
                              not args.no_profile, args.timeout, args.solver_option)
                    if row["status"] == "ok":
                        if expected is None:
                            expected = row["count"]
                        elif row["count"] != expected:
                            row["status"] = "count-mismatch"
                    row["repetition"] = repetition + 1
                    if writer is None:
                        writer = csv.DictWriter(stream, fieldnames=row.keys())
                        writer.writeheader()
                    writer.writerow(row)
                    stream.flush()
                    rows.append(row)
                    key_time = (f"{row['key_seconds']}s" if row["key_seconds"] else
                                ("n/a" if row["profile"] else "off"))
                    print(f"{instance.name} {row['mode']} #{repetition + 1}: "
                          f"{row['status']}, wall={row['wall_seconds']}s, key={key_time}")
    return int(any(row["status"] != "ok" for row in rows))


if __name__ == "__main__":
    raise SystemExit(main())
