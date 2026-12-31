#!/usr/bin/env python3
"""Run one pass of PBSim with a local BICP fixpoint, root Kv/Kc and continuous LP."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, as_completed
import csv
from pathlib import Path
import re
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "benchmarks"
OUTPUT = DATA / "pre"
DATASETS = ("auction", "knapsack", "graph")
FIELDS = ("instance", "status", "preprocessing_s", "input_bytes", "output_bytes")
ISSUE_FIELDS = ("instance", "status", "timeout_s", "error")


def write_rows(path, fields, rows):
    with tempfile.NamedTemporaryFile("w", dir=path.parent, newline="", delete=False) as stream:
        writer = csv.DictWriter(stream, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    Path(stream.name).replace(path)


def inputs():
    cases = []
    for dataset in DATASETS:
        names = (DATA / f"{dataset}_order.txt").read_text().splitlines()
        if not names or len(set(names)) != len(names):
            raise ValueError(f"Empty or duplicate entries in {dataset}_order.txt")
        for name in names:
            if Path(name).name != name or not name.endswith(".opb"):
                raise ValueError(f"Invalid OPB name: {name!r}")
            case = Path(dataset) / name
            if not (DATA / "opb" / case).is_file():
                raise FileNotFoundError(DATA / "opb" / case)
            cases.append(case)
    return cases


def process(case, timeout):
    source, target = DATA / "opb" / case, OUTPUT / case
    # Publish only complete OPBs, so an interrupted run can safely resume.
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        staged = Path(tmp) / "output.part"
        run = subprocess.run([ROOT / "PBSim", "-output", staged, source],
                             capture_output=True, text=True, timeout=timeout)
        status = re.search(r"\b(simplified|unchanged|unsat|direct_count) 1\b", run.stderr)
        seconds = re.search(r"PBSim: preprocessing_time (\S+) s", run.stderr)
        if (run.returncode or not status or not seconds or not staged.stat().st_size):
            raise RuntimeError(run.stderr.strip() or f"PBSim exit {run.returncode}")
        row = (case.as_posix(), status[1], seconds[1], source.stat().st_size, staged.stat().st_size)
        staged.replace(target)
        return dict(zip(FIELDS, row))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=int, help="per-instance wall time in seconds (default: unlimited)")
    parser.add_argument("--jobs", type=int, default=4, help="number of concurrent PBSim processes")
    parser.add_argument("--dataset", choices=DATASETS, help="run only this dataset (default: all)")
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.timeout is not None and args.timeout < 1:
        parser.error("--timeout must be positive")
    if not (ROOT / "PBSim").is_file():
        parser.error("build PBSim with 'make pbsim' first")
    cases = inputs()
    for dataset in DATASETS:
        (OUTPUT / dataset).mkdir(parents=True, exist_ok=True)

    log = OUTPUT / "results.csv"
    done = {}
    if log.exists():
        with log.open(newline="") as stream:
            previous = {Path(row["instance"]): row for row in csv.DictReader(stream)}
        for case in cases:
            row = previous.get(case)
            target = OUTPUT / case
            if (row and target.is_file() and str(target.stat().st_size) == row["output_bytes"]
                    and str((DATA / "opb" / case).stat().st_size) == row["input_bytes"]):
                done[case] = row

    issue_log = OUTPUT / "issues.csv"
    issues = {}
    if issue_log.exists():
        with issue_log.open(newline="") as stream:
            issues = {Path(row["instance"]): row for row in csv.DictReader(stream)
                      if Path(row["instance"]) not in done}

    def checkpoint():
        write_rows(log, FIELDS, (done[c] for c in cases if c in done))
        if issues or issue_log.exists():
            write_rows(issue_log, ISSUE_FIELDS, (issues[c] for c in cases if c in issues))

    # Filter the work queue only. Checkpoints must retain other datasets.
    selected = [case for case in cases if not args.dataset or case.parts[0] == args.dataset]
    pending = [case for case in selected if case not in done]
    counts = Counter(done[case]["status"] for case in selected if case in done)
    completed = len(selected) - len(pending)
    print(f"{OUTPUT}\n{completed}/{len(selected)} complete, {len(pending)} pending, "
          f"jobs={args.jobs}, timeout={args.timeout}", flush=True)
    start = time.monotonic()
    failed = 0
    pool = ThreadPoolExecutor(max_workers=args.jobs)
    try:
        futures = {pool.submit(process, case, args.timeout): case for case in pending}
        for future in as_completed(futures):
            case = futures[future]
            try:
                done[case] = future.result()
            except subprocess.TimeoutExpired:
                failed += 1
                issues[case] = dict(instance=case.as_posix(), status="timeout", timeout_s=args.timeout)
                print(f"TIMEOUT {case} after {args.timeout}s", flush=True)
            except (OSError, RuntimeError) as error:
                failed += 1
                issues[case] = dict(instance=case.as_posix(), status="failed", error=str(error))
                print(f"FAILED {case} {error}", flush=True)
            else:
                issues.pop(case, None)
                counts[done[case]["status"]] += 1
            completed += 1
            if completed % 25 == 0 or completed == len(selected):
                checkpoint()
                print(f"{completed}/{len(selected)} {dict(counts)} failed={failed}", flush=True)
    except KeyboardInterrupt:
        checkpoint()
        print("Interrupted. Run the same command to resume.")
        return 130
    finally:
        pool.shutdown(cancel_futures=True)
    print(f"Elapsed {time.monotonic() - start:.2f}s, failed={failed}, log={log}")
    return int(failed != 0)


if __name__ == "__main__":
    raise SystemExit(main())
