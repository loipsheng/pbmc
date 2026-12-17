#!/usr/bin/env python3
"""Serial, checkpointed heuristic comparisons with exact-count agreement checks."""

import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
from pbmc_output import parse_count, parse_stats
import platform
import re
import statistics
import subprocess
import time

DEFAULT_MODES = ("legacy", "dhp", "dhp-p", "bc", "bc-p", "shp")
MODES = DEFAULT_MODES + ("td", "vcis", "dyvcis", "dyvcis-tight", "dyvcis-p", "dyvcis-tight-p",
                         "random", "wdeg", "domwdeg", "domwdeg-p")


def digest(path):
    result = hashlib.sha256()
    with path.open("rb") as source:
        for block in iter(lambda: source.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


def header(path):
    with path.open() as source:
        text = source.read(4096)
    n = re.search(r"#variable\s*=\s*(\d+)", text)
    m = re.search(r"#constraint\s*=\s*(\d+)", text)
    return (int(n[1]) if n else None, int(m[1]) if m else None)


def sample(root, per_family, minimum, maximum):
    chosen = []
    for name, directory in (("auction", root / "opb/auction"),
                            ("knapsack", root / "opb/knapsack"),
                            ("graph", root / "opb/graph"),
                            ("cost-graph", root / "cost-graph")):
        candidates = []
        for path in sorted(directory.glob("*.opb")):
            n, m = header(path)
            if n is not None and minimum <= n <= maximum:
                candidates.append((n, m or 0, path.name, path))
        candidates.sort()
        if len(candidates) < per_family:
            raise ValueError(f"not enough {name} instances in variable range")
        # Declared-variable quantiles only; no runtime-dependent selection.
        for i in range(per_family):
            fraction = (i + 0.5) / per_family
            index = min(len(candidates) - 1, int(fraction * len(candidates)))
            chosen.append((name, candidates[index][-1]))
    return chosen


def run(solver, instance, mode, seed, timeout, profile, memory, max_cells):
    command = [str(solver),
               f"-heuristic={mode}", f"-heuristic-seed={seed}",
               f"-cache-max-cells={max_cells}", f"-mem-lim={memory}"]
    if profile == "plain":
        command.append("-ablation=1:2:3:4:5:6:7:8:9:10")
    command.append(str(instance))
    result = {"mode": mode, "seed": seed, "command": command}
    start = time.perf_counter()
    try:
        process = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, timeout=timeout, check=False)
        output = process.stdout
        result["returncode"] = process.returncode
        count = parse_count(output)
        result["status"] = "ok" if process.returncode == 0 and count is not None else "error"
        if result["status"] == "ok":
            result["count"] = count  # preserve arbitrary-precision integer text
        elif "INDETERMINATE (out of memory)" in output or "OutOfMemoryException" in output:
            result["status"] = "memory_limit"
    except subprocess.TimeoutExpired as error:
        result["status"] = "timeout"
        output = error.stdout or ""
        if isinstance(output, bytes):
            output = output.decode(errors="replace")
    except OSError as error:
        result["status"] = "error"
        output = str(error)
    result["wall_seconds"] = time.perf_counter() - start
    result["stats"] = parse_stats(output)
    return result, output


def number(stats, key):
    match = re.match(r"\d+", stats.get(key, ""))
    return int(match[0]) if match else None


def overhead(stats):
    match = re.search(r"view ([0-9.]+), select ([0-9.]+)", stats.get("Heuristic time", ""))
    shp = re.search(r"time ([0-9.]+) s", stats.get("Heuristic SHP", ""))
    return sum(map(float, match.groups())) + (float(shp[1]) if shp else 0) if match else None


def summarize(runs, modes, timeout):
    summaries = []
    for mode in modes:
        group = [r for r in runs if r["mode"] == mode]
        complete = [r for r in group if r["status"] == "ok"]
        summaries.append({
            "mode": mode, "completed": len(complete), "total": len(group),
            "timeouts": sum(r["status"] == "timeout" for r in group),
            "errors": sum(r["status"] == "error" for r in group),
            "memory_limits": sum(r["status"] == "memory_limit" for r in group),
            "median_completed_wall_seconds": statistics.median(r["wall_seconds"] for r in complete) if complete else None,
            "mean_par2_seconds": statistics.mean(r["wall_seconds"] if r["status"] == "ok" else 2 * timeout for r in group),
            "median_decisions": median_stat(complete, lambda r: number(r["stats"], "decisions")),
            "median_cache_hits": median_stat(complete, lambda r: number(r["stats"], "Cache hit")),
            "median_components": median_stat(complete, lambda r: number(r["stats"], "Components")),
            "median_heuristic_seconds": median_stat(complete, lambda r: overhead(r["stats"])),
        })
    return summaries


def median_stat(runs, getter):
    values = [getter(r) for r in runs]
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("instances", nargs="*", type=Path)
    parser.add_argument("--solver", type=Path, required=True, help="Use build/PBCSim-stats for detailed statistics.")
    parser.add_argument("--output", type=Path, required=True, help="new output directory")
    parser.add_argument("--benchmark-root", type=Path, default=Path("benchmarks"))
    parser.add_argument("--sample-per-family", type=int, default=3)
    parser.add_argument("--min-vars", type=int, default=20)
    parser.add_argument("--max-vars", type=int, default=300)
    parser.add_argument("--modes", nargs="+", choices=MODES, default=list(DEFAULT_MODES))
    parser.add_argument("--seeds", nargs="+", type=int, default=[1, 2, 3])
    parser.add_argument("--timeout", type=float, default=2)
    parser.add_argument("--profile", choices=("simplified", "plain"), default="plain")
    parser.add_argument("--memory-mb", type=int, default=4096)
    parser.add_argument("--cache-max-cells", type=int, default=512)
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0 or args.sample_per_family < 1:
        parser.error("timeout must be finite positive; sample-per-family must be positive")
    if (args.min_vars < 1 or args.max_vars < args.min_vars or args.memory_mb < 1 or
            not 0 <= args.cache_max_cells <= 2147483647 or any(seed < 0 or seed > 2147483647 for seed in args.seeds)):
        parser.error("invalid variable range, memory/cache limit or seed")
    if len(set(args.modes)) != len(args.modes):
        parser.error("modes must be unique")
    solver = args.solver.resolve(strict=True)
    selected = ([(p.parent.name, p.resolve(strict=True)) for p in args.instances] if args.instances
                else sample(args.benchmark_root, args.sample_per_family, args.min_vars, args.max_vars))
    if not solver.is_file() or any(not p.is_file() for _, p in selected):
        parser.error("solver and instances must be files")
    # Refuse to overwrite any existing output, including an input directory.
    args.output.mkdir(exist_ok=False)
    report = {"solver": str(solver), "solver_sha256": digest(solver),
              "runner_sha256": digest(Path(__file__).resolve()),
              "platform": platform.platform(), "profile": args.profile,
              "timeout": args.timeout, "seeds": args.seeds, "modes": args.modes,
              "memory_mb": args.memory_mb, "cache_max_cells": args.cache_max_cells,
              "selection": "explicit" if args.instances else "declared-variable quantiles",
              "variable_range": [args.min_vars, args.max_vars], "runs": [], "instances": []}
    for index, (family, path) in enumerate(selected):
        path = path.resolve()
        n, m = header(path)
        report["instances"].append({"index": index, "family": family, "path": str(path),
            "sha256": digest(path), "variables": n, "rows": m})
    (args.output / "manifest.json").write_text(json.dumps({k: v for k, v in report.items() if k != "runs"}, indent=2) + "\n")
    failed = False
    with (args.output / "runs.jsonl").open("x") as checkpoint:
        for item in report["instances"]:
            instance_runs = []
            for repetition, seed in enumerate(args.seeds):
                shift = (item["index"] + repetition) % len(args.modes)
                modes = args.modes[shift:] + args.modes[:shift]
                for mode in modes:
                    result, output = run(solver, Path(item["path"]), mode, seed, args.timeout,
                                         args.profile, args.memory_mb, args.cache_max_cells)
                    result.update(instance=item["index"], repetition=repetition)
                    logfile = f"{item['index']:03}-{mode}-{repetition}.log"
                    (args.output / logfile).write_text(output)
                    result["log"] = logfile
                    checkpoint.write(json.dumps(result) + "\n")
                    checkpoint.flush()
                    instance_runs.append(result)
                    report["runs"].append(result)
                    failed |= result["status"] == "error"
                    print(item["index"], mode, seed, result["status"],
                          f"{result['wall_seconds']:.3f}s", flush=True)
            counts = {r["count"] for r in instance_runs if r["status"] == "ok"}
            item["count_check"] = "mismatch" if len(counts) > 1 else ("agreement-only" if counts else "no-completed-count")
            failed |= len(counts) > 1
            item["summary"] = summarize(instance_runs, args.modes, args.timeout)
            (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    with (args.output / "summary.csv").open("x", newline="") as destination:
        rows = [dict(instance=item["index"], family=item["family"], path=item["path"],
                     count_check=item["count_check"], **s) for item in report["instances"] for s in item["summary"]]
        writer = csv.DictWriter(destination, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)
    print("report:", args.output / "report.json", flush=True)
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
