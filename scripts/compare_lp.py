#!/usr/bin/env python3
"""Paired LP scans; wall deadlines and incomplete counts are explicit outcomes."""

import argparse
import hashlib
import json
import math
import re
import statistics
import subprocess
import time
from pathlib import Path


RULES = {"sblp": 10, "sclp": 11, "rirlp": 12, "all": None, "off": 0}
COUNT = re.compile(r"^c s exact arb int ([0-9]+)$", re.MULTILINE)
STAT = re.compile(r"^c o (.*?)\s+=\s+(.*?)\s*$", re.MULTILINE)


def digest(path):
    value = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            value.update(block)
    return value.hexdigest()


def run(solver, instance, rule, full, timeout, cache="residual"):
    identifier = RULES[rule]
    disabled = [] if identifier is None else [i for i in range(1, 13) if i != identifier]
    command = [str(solver), "-no-td", "-mode=0", "-inprocess", "-vs=0",
               f"-simp-cache={cache}", "-ablation=" + ":".join(map(str, disabled)),
               "-lp-full" if full else "-no-lp-full", str(instance)]
    result = {"rule": rule, "profile": "full" if full else "budget", "command": command}
    start = time.perf_counter()
    try:
        process = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, timeout=timeout, check=False)
        result["returncode"] = process.returncode
        output = process.stdout
        match = COUNT.search(output)
        result["status"] = "ok" if process.returncode == 0 and match else "error"
        if result["status"] == "ok":
            result["count"] = match[1]  # retain arbitrary-length integer text
    except subprocess.TimeoutExpired as error:
        result["status"] = "timeout"
        output = error.stdout or ""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
    except OSError as error:
        result["status"] = "error"
        output = str(error)
    result["wall_seconds"] = time.perf_counter() - start
    result["stats"] = dict(STAT.findall(output))
    result["output"] = output
    return result


def check_counts(runs):
    counts = {r["count"] for r in runs if r["status"] == "ok"}
    if len(counts) > 1:
        raise ValueError("completed runs disagree on exact MC")
    return "agreement-only" if len(counts) == 1 else "no-completed-count"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("instances", nargs="+", type=Path)
    parser.add_argument("--solver", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--timeout", type=float, default=5.0)
    parser.add_argument("--repeat", type=int, default=3)
    parser.add_argument("--rules", nargs="+", choices=tuple(RULES)[:-1],
                        default=["sblp", "sclp", "rirlp"])
    parser.add_argument("--cache", choices=("legacy", "bypass", "residual"), default="residual")
    args = parser.parse_args()
    if args.repeat < 1 or not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("repeat and finite timeout must be positive")
    solver = args.solver.resolve(strict=True)
    instances = [path.resolve(strict=True) for path in args.instances]
    if not solver.is_file() or any(not path.is_file() for path in instances):
        parser.error("solver and instances must be files")
    if not args.output.parent.is_dir():
        parser.error("report parent directory must exist")
    if args.output.resolve() in [solver, *instances] or args.output.exists() or args.output.is_symlink():
        parser.error("output must be a new report path, not an input or solver")
    report = {"solver": str(solver), "solver_sha256": digest(solver),
              "timeout": args.timeout, "repeat": args.repeat, "cache": args.cache, "instances": []}
    failed = False
    for instance in instances:
        sample = {"path": str(instance), "sha256": digest(instance),
                  "runs": []}
        for repetition in range(args.repeat):
            jobs = [("off", False)] + [(rule, full) for rule in args.rules for full in (False, True)]
            if repetition % 2:
                jobs.reverse()  # alternate first/second profile, never run paired jobs concurrently
            for rule, full in jobs:
                result = run(solver, instance, rule, full, args.timeout, args.cache)
                result["repetition"] = repetition
                sample["runs"].append(result)
                failed |= result["status"] == "error"
        try:
            sample["count_check"] = check_counts(sample["runs"])
        except ValueError as error:
            sample["count_check"] = str(error)
            failed = True
        sample["summary"] = []
        for rule, full in [("off", False)] + [(r, f) for r in args.rules for f in (False, True)]:
            group = [r for r in sample["runs"] if r["rule"] == rule and
                     r["profile"] == ("full" if full else "budget")]
            completed = [r["wall_seconds"] for r in group if r["status"] == "ok"]
            summary = {"rule": rule, "profile": "full" if full else "budget",
                       "completed": len(completed), "total": len(group),
                       "timeouts": sum(r["status"] == "timeout" for r in group),
                       "errors": sum(r["status"] == "error" for r in group),
                       "median_completed_wall_seconds": statistics.median(completed) if completed else None}
            sample["summary"].append(summary)
            print(instance.name, rule, summary["profile"], f"{len(completed)}/{len(group)}",
                  summary["median_completed_wall_seconds"], flush=True)
        report["instances"].append(sample)
        # Checkpoint completed samples, including failures and timeouts.
        args.output.write_text(json.dumps(report, indent=2) + "\n")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
