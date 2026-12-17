#!/usr/bin/env python3
"""Compare migrated branch heuristics with exhaustive Boolean counting."""
import argparse
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from mc_oracle import count_models
from run_gate_0b import random_opb


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    parser.add_argument("--patoh", action="store_true")
    args = parser.parse_args()
    modes = ["legacy", "td", "vcis", "random", "bc", "wdeg", "domwdeg", "bc-p", "domwdeg-p"]
    if args.patoh:
        modes.extend(("dhp", "dhp-p", "shp"))
    checks = 0
    persistent_hits = {mode: 0 for mode in modes if mode.endswith("-p")}
    dynamic_hits = {"dyvcis-p": 0, "dyvcis-tight-p": 0}
    with tempfile.TemporaryDirectory(prefix="pbmc-heuristics-") as directory:
        root = Path(directory)
        cases = sorted((Path(__file__).parent / "cases").glob("*.opb"))
        # Exhaustive enumeration is bounded; include all existing small cases.
        from mc_oracle import parse_opb
        # overflow_* are intentional parser-rejection fixtures, not solving inputs.
        cases = [case for case in cases if not case.name.startswith("overflow_")
                 and parse_opb(case)[0] <= 10]
        rng = random.Random(20261203)
        cycle = root / "persistent-cycle.opb"
        cycle.write_text("* #variable= 6 #constraint= 6\n" + "\n".join(
            f"+1 x{i + 1} +1 x{(i + 1) % 6 + 1} >= 1 ;" for i in range(6)) + "\n")
        cases.append(cycle)
        for index in range(40):
            case = root / f"random-{index}.opb"
            case.write_text(random_opb(rng, index))
            cases.append(case)
        for case in cases:
            expected = count_models(case)
            for vcis in ("dyvcis", "dyvcis-tight", "dyvcis-p", "dyvcis-tight-p"):
                for switches in (("-ablation=1:2:3:4:5:6:7:8:9:10",),
                                 ("-cache-max-cells=0", "-no-bj"), ("-cache-max-cells=20",)):
                    result = subprocess.run([str(args.solver.resolve()),
                        f"-heuristic={vcis}", *switches, str(case)],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
                    match = re.search(r"^c s exact arb int (\d+)$", result.stdout, re.M)
                    if result.returncode or not match or int(match[1]) != expected:
                        raise AssertionError(f"{case.name} {vcis} {switches}: expected {expected}\n{result.stdout}")
                    checks += 1
                    counters = re.search(r"Dynamic VCIS choices\s+= (\d+), recomputations (\d+), hits (\d+)", result.stdout)
                    if counters:
                        calls, recomputations, hits = map(int, counters.groups())
                        if vcis in dynamic_hits:
                            dynamic_hits[vcis] += hits
                        elif hits or calls != recomputations:
                            raise AssertionError("non-P dynamic mode reused candidates")
                        views = re.search(r"Heuristic row views\s+= (\d+), numeric (\d+)", result.stdout)
                        if not views or tuple(map(int, views.groups())) != (recomputations, recomputations):
                            raise AssertionError("dynamic pool hit built unused residual rows")
            for mode in modes:
                for switches in (("-ablation=1:2:3:4:5:6:7:8:9:10",),
                                 ("-cache-max-cells=0", "-no-bj"),
                                 ("-cache-max-cells=20",)):
                    result = subprocess.run([str(args.solver.resolve()),
                        f"-heuristic={mode}", "-heuristic-seed=7", *switches, str(case)],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
                    match = re.search(r"^c s exact arb int (\d+)$", result.stdout, re.M)
                    if result.returncode or not match or int(match[1]) != expected:
                        raise AssertionError(f"{case.name} {mode} {switches}: expected {expected}\n{result.stdout}")
                    checks += 1
                    if mode in persistent_hits:
                        queue = re.search(r"Heuristic P queue\s+= hits (\d+), skips (\d+), rebuilds (\d+)", result.stdout)
                        if queue:
                            persistent_hits[mode] += int(queue[1])
                            views = re.search(r"Heuristic row views\s+= (\d+), numeric (\d+)", result.stdout)
                            if not views or tuple(map(int, views.groups())) != (int(queue[3]), 0):
                                raise AssertionError("structural pool hit built unused residual rows")
                    if mode == "random":
                        views = re.search(r"Heuristic row views\s+= (\d+), numeric (\d+)", result.stdout)
                        if views and any(map(int, views.groups())):
                            raise AssertionError("variable-only heuristic built residual rows")
                    if mode == "shp":
                        builds = re.search(r"Heuristic SHP\s+= builds (\d+)", result.stdout)
                        if builds and int(builds[1]) > 1:
                            raise AssertionError("SHP root order rebuilt during search")
        for mode, hits in persistent_hits.items():
            if hits == 0:
                raise AssertionError(f"{mode} never reused a candidate queue")
        if not all(dynamic_hits.values()):
            raise AssertionError("a dynamic P mode never reused a candidate pool")
        for options in (("-heuristic=unknown",), ("-heuristic=dom",), ("-heuristic=gap",),
                        ("-heuristic=gap-tight-p",), ("-heuristic=dyvcis", "-vs=0"),
                        ("-heuristic=external",), ("-varscore=file.txt",), ("-heuristic=bc", "-mode=2"),
                        ("-td",), ("-no-td",), ("-vcis=on",), ("-vcis-pool-size=16",),
                        ("-coef=100",), ("-heuristic-pool",), ("-no-heuristic-pool",),
                        ("-heuristic-pool-size=16",), ("-heuristic-scale=100",),
                        ("-heuristic-fallback=legacy",)):
            result = subprocess.run([str(args.solver.resolve()), *options, str(cases[0])],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
            if result.returncode == 0:
                raise AssertionError(f"unsupported option accepted: {options}")
        if not args.patoh:
            for mode in ("dhp", "dhp-p", "shp"):
                result = subprocess.run([str(args.solver.resolve()), f"-heuristic={mode}", str(cases[0])],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
                if result.returncode == 0 or "PBMC_USE_PATOH=ON" not in result.stdout:
                    raise AssertionError("PaToH-disabled startup guard failed")
    print(f"heuristic exact-count checks passed: {checks}")


if __name__ == "__main__":
    main()
