#!/usr/bin/env python3
"""LP timing scopes, disabled paths and exact-count regressions."""

from __future__ import annotations

import argparse
import math
import re
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models
from run_gate_4b import count, stat
from run_gate_5_lp1 import backbone_formula
from run_gate_5_lp2 import joint_formula
from run_gate_5_lp3 import redundant_formula
from run_rpr_opposite import OFF, run


def seconds(output, label):
    match = re.search(rf"^c o {re.escape(label)}\s+=\s+(\S+) s$", output, re.MULTILINE)
    if match is None:
        raise AssertionError(f"missing timer {label}")
    value = float(match[1])
    if not math.isfinite(value) or value < 0:
        raise AssertionError(f"invalid timer {label}={value}")
    return value


def check(solver, path, rule, cache, disabled=False):
    ablation = OFF if disabled else ":".join(str(i) for i in range(1, 13) if i != rule)
    result = run(solver, path, cache, ablation)
    label = f"{path.name}/{cache}/{ablation}"
    if count(result, label) != count_models(path):
        raise AssertionError(f"{label}: timing changed exact MC")
    compiled = re.search(r"^c o LP backend\s+=\s+GLPK$", result.stdout, re.MULTILINE) is not None
    for name, identifier in (("SB-LP", 10), ("SC-LP", 11), ("RIR-LP", 12)):
        total = seconds(result.stdout, f"{name} time")
        glpk = seconds(result.stdout, f"{name} GLPK time")
        exact = seconds(result.stdout, f"{name} exact time")
        solve = seconds(result.stdout, f"{name} exact solve time")
        overhead = seconds(result.stdout, f"{name} exact overhead time")
        other = seconds(result.stdout, f"{name} other time")
        # The existing total is printed to 6 decimals; sub-timers use 9.
        if exact + 2e-6 < solve or total + 2e-6 < glpk + exact:
            raise AssertionError(f"{label}: nested timers exceed their parent")
        if abs(overhead - max(0.0, exact - solve)) > 2e-6:
            raise AssertionError(f"{label}: incorrect exact-overhead timer")
        if abs(other - max(0.0, total - glpk - exact)) > 2e-6:
            raise AssertionError(f"{label}: incorrect other timer")
        if disabled or not compiled or identifier != rule:
            if any((total, glpk, exact, solve, overhead, other)):
                raise AssertionError(f"{label}: disabled rule accrued time")
        elif (stat(result.stdout, f"{name} MIP calls", label) == 0 or
              stat(result.stdout, f"{name} exact checks", label) == 0 or
              stat(result.stdout, f"{name} exact passed", label) == 0):
            raise AssertionError(f"{label}: did not exercise GLPK and exact-check paths")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    formulas = {
        10: backbone_formula(False, False, 0),
        11: joint_formula((False, False, False, False)),
        12: redundant_formula((False, False, False, False)),
    }
    with tempfile.TemporaryDirectory(prefix="pbmc-lp-time-") as directory:
        root = Path(directory)
        for rule, formula in formulas.items():
            path = root / f"rule_{rule}.opb"
            path.write_text(formula)
            for cache in ("legacy", "bypass", "residual"):
                check(solver, path, rule, cache)
            check(solver, path, rule, "residual", disabled=True)
    print("LP split CPU timers, disabled paths and exact-MC checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
