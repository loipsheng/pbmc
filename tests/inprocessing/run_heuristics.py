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
    modes = ["legacy", "dom", "random", "bc", "wdeg", "domwdeg", "bc-p", "domwdeg-p"]
    if args.patoh:
        modes.extend(("dhp", "dhp-p", "shp"))
    checks = 0
    persistent_hits = {mode: 0 for mode in modes if mode.endswith("-p")}
    dynamic_hits = {"gap-p": 0, "gap-tight-p": 0}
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
            dynamic_decisions = {}
            for vcis in ("gap", "gap-tight", "gap-p", "gap-tight-p"):
                for switches in (("-ablation=1:2:3:4:5:6:7:8:9:10:11:12",),
                                 ("-simp-cache=bypass", "-no-bj"), ("-simp-cache=residual",)):
                    for pool in ((1, 3) if vcis.endswith("-p") else (1,)):
                        result = subprocess.run([str(args.solver.resolve()), "-verb=2", "-td", "-vs=1",
                            "-mode=0", "-heuristic=legacy", f"-vcis={vcis}", f"-vcis-pool-size={pool}",
                            *switches, str(case)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, timeout=20)
                        match = re.search(r"^c s exact arb int (\d+)$", result.stdout, re.M)
                        if result.returncode or not match or int(match[1]) != expected:
                            raise AssertionError(f"{case.name} {vcis} pool={pool} {switches}: expected {expected}\n{result.stdout}")
                        checks += 1
                        decision_match = re.search(r"^c o decisions\s+=\s+(\d+)", result.stdout, re.M)
                        if decision_match:
                            dynamic_decisions[(vcis, pool, switches)] = int(decision_match[1])
                        counters = re.search(r"Dynamic VCIS choices\s+= (\d+), recomputations (\d+), hits (\d+)", result.stdout)
                        if counters:
                            calls, recomputations, hits = map(int, counters.groups())
                            if (not vcis.endswith("-p") or pool == 1) and (hits or calls != recomputations):
                                raise AssertionError("non-P or K=1 dynamic mode reused a pool")
                            if vcis in dynamic_hits:
                                dynamic_hits[vcis] += hits
            for (vcis, pool, switches), decisions in dynamic_decisions.items():
                if vcis.endswith("-p") and pool == 1:
                    if decisions != dynamic_decisions[(vcis[:-2], 1, switches)]:
                        raise AssertionError("K=1 dynamic P mode changed decision count")
            for mode in modes:
                for switches in (("-ablation=1:2:3:4:5:6:7:8:9:10:11:12",),
                                 ("-simp-cache=bypass", "-no-bj"),
                                 ("-simp-cache=residual",)):
                    result = subprocess.run([str(args.solver.resolve()), "-verb=2", "-no-td", "-mode=0",
                        f"-heuristic={mode}", "-heuristic-seed=7", *switches, str(case)],
                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
                    match = re.search(r"^c s exact arb int (\d+)$", result.stdout, re.M)
                    if result.returncode or not match or int(match[1]) != expected:
                        raise AssertionError(f"{case.name} {mode} {switches}: expected {expected}\n{result.stdout}")
                    checks += 1
                    if mode in persistent_hits:
                        queue = re.search(r"Heuristic P queue\s+= hits (\d+)", result.stdout)
                        if queue:
                            persistent_hits[mode] += int(queue[1])
                    if mode == "shp":
                        builds = re.search(r"Heuristic SHP\s+= builds (\d+)", result.stdout)
                        if builds and int(builds[1]) > 1:
                            raise AssertionError("SHP root order rebuilt during search")
        for mode, hits in persistent_hits.items():
            if hits == 0:
                raise AssertionError(f"{mode} never reused a candidate queue")
        if not all(dynamic_hits.values()):
            raise AssertionError("a dynamic P mode never reused a candidate pool")
        for options in (("-heuristic=unknown",),
                        ("-vcis=gap", "-no-td"), ("-vcis=gap", "-vs=0"),
                        ("-vcis=gap", "-heuristic=bc"), ("-vcis=gap", "-mode=2"),
                        ("-vcis=gap", "-ddnnf"), ("-vcis=gap-p", "-vcis-pool-size=0"),
                        ("-heuristic-fallback=unknown",),
                        ("-heuristic=bc", "-mode=2"), ("-heuristic=bc", "-ddnnf")):
            result = subprocess.run([str(args.solver.resolve()), "-verb=2", *options, str(cases[0])],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
            if result.returncode == 0:
                raise AssertionError(f"unsupported option accepted: {options}")
        if not args.patoh:
            for mode in ("dhp", "dhp-p", "shp"):
                result = subprocess.run([str(args.solver.resolve()), "-verb=2", f"-heuristic={mode}", str(cases[0])],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=20)
                if result.returncode == 0 or "PBMC_USE_PATOH=ON" not in result.stdout:
                    raise AssertionError("PaToH-disabled startup guard failed")
    print(f"heuristic exact-count checks passed: {checks}")


if __name__ == "__main__":
    main()
