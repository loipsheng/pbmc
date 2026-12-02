#!/usr/bin/env python3
"""Untruncated LP scans retain exact-count, ablation and checker semantics."""

import argparse
import random
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))

from compare_lp import check_counts, run
from mc_oracle import count_models
from run_gate_4b import stat
from run_gate_5_lp1 import backbone_formula
from run_gate_5_lp2 import joint_formula
from run_gate_5_lp3 import redundant_formula
from run_rpr_opposite import OFF, run as original_run


def verify(result, path, expected, full):
    if result["status"] != "ok" or result["count"] != str(expected):
        raise AssertionError(f"{path}: {result}")
    if "LP backend" in result["stats"] and result["stats"].get("LP scan") != ("full" if full else "budget"):
        raise AssertionError("missing or incorrect scan profile")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    with patch("compare_lp.subprocess.run", side_effect=subprocess.TimeoutExpired(
            "solver", 1, output=b"c s exact arb int 99\n")):
        interrupted = run(solver, Path("not-executed.opb"), "sblp", False, 1)
        if interrupted["status"] != "timeout" or "count" in interrupted:
            raise AssertionError("partial output from timeout became a valid count")
    for code, output in ((1, "c s exact arb int 99\n"), (0, "no count\n")):
        with patch("compare_lp.subprocess.run", return_value=subprocess.CompletedProcess(
                "solver", code, stdout=output)):
            failed = run(solver, Path("not-executed.opb"), "sblp", False, 1)
            if failed["status"] != "error" or "count" in failed:
                raise AssertionError("failed or incomplete run became a valid count")
    with tempfile.TemporaryDirectory(prefix="pbmc-lp-full-") as directory:
        path = Path(directory) / "input.opb"
        path.write_text(backbone_formula(False, False, 0))
        baseline = original_run(solver, path, "residual", OFF)
        compiled = "LP backend              = GLPK" in baseline.stdout
        for extra in (("-no-inprocess",), ("-mode=1",), ("-ddnnf",)):
            rejected = original_run(solver, path, "legacy", OFF, "-lp-full", *extra)
            if rejected.returncode == 0 or "-lp-full requires" not in rejected.stdout:
                raise AssertionError(f"invalid full-mode combination accepted: {extra}")
        if not compiled:
            rejected = original_run(solver, path, "residual", OFF, "-lp-full")
            if rejected.returncode == 0 or "GLPK-enabled build" not in rejected.stdout:
                raise AssertionError("compiled-out GLPK silently accepted full scan")
            return 0
        for rule, formula in (("sblp", backbone_formula(False, False, 0)),
                              ("sclp", joint_formula((False,) * 4)),
                              ("rirlp", redundant_formula((False,) * 4))):
            path.write_text(formula)
            expected = count_models(path)
            for cache in ("legacy", "bypass", "residual"):
                pair = [run(solver, path, rule, full, 30, cache) for full in (False, True)]
                for full, result in zip((False, True), pair):
                    verify(result, path, expected, full)
                    name = {"sblp": "SB-LP", "sclp": "SC-LP", "rirlp": "RIR-LP"}[rule]
                    if stat(result["output"], f"{name} exact passed", rule) == 0:
                        raise AssertionError("successful exact checker path not exercised")
                check_counts(pair)
        rng = random.Random(120216)
        formulas = ["* #variable= 5 #constraint= 3\n+1 x1 +1 x2 = 1 ;\n"
                    "+1 x2 +1 ~x3 >= 1 ;\n+1 x4 +1 x5 <= 1 ;\n"]
        for _ in range(6):
            rows = []
            for _ in range(5):
                terms = [f"{rng.choice((-3, -1, 1, 2, 4)):+d} "
                         f"{rng.choice(('', '~'))}x{v}" for v in range(1, 6)]
                rows.append(" ".join(terms) + f" {rng.choice(('>=', '<=', '='))} {rng.randrange(-3, 8)} ;")
            formulas.append("* #variable= 5 #constraint= 5\n" + "\n".join(rows) + "\n")
        for formula in formulas:
            path.write_text(formula)
            expected = count_models(path)
            for cache in ("legacy", "bypass", "residual"):
                for full in (False, True):
                    verify(run(solver, path, "all", full, 30, cache), path, expected, full)
        path.write_text(backbone_formula(False, False, 0))
        disabled = run(solver, path, "off", True, 30)
        verify(disabled, path, count_models(path), True)
        for name in ("SB-LP", "SC-LP", "RIR-LP"):
            if stat(disabled["output"], f"{name} calls", name) != 0:
                raise AssertionError("full scan bypassed ablation")
    try:
        check_counts([{"status": "ok", "count": "1"}, {"status": "ok", "count": "2"}])
    except ValueError:
        pass
    else:
        raise AssertionError("count mismatch was accepted")
    if check_counts([{"status": "timeout"}]) != "no-completed-count":
        raise AssertionError("timeout was treated as a completed count")
    print("LP full/budget scans, exact checks, ablation and cache-mode oracles passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
