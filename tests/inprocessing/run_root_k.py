#!/usr/bin/env python3
"""Check the root threshold against an all-pair oracle and verify model counts."""

import argparse
import math
import random
import re
import subprocess
import sys
import tempfile
from fractions import Fraction
from itertools import combinations
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models, parse_opb
from run_gate_4b import count
from run_rpr_opposite import OFF


def expected(path):
    _, rows = parse_opb(path)
    seen, supports = set(), []
    for row in rows:
        net = {}
        for term in row.terms:
            seen.add(term.variable)
            net[term.variable] = net.get(term.variable, 0) + (
                -term.coefficient if term.negated else term.coefficient)
        supports.append({v for v, coefficient in net.items() if coefficient})
    pairs = len(rows) * (len(rows) - 1) // 2
    values = {"Root K state": "complete",
              "Root K policy": "SC/SC-LP", "Root K n0": str(len(seen)),
              "Root K m0": str(len(rows)), "Root K all pairs": str(pairs),
              "Root K Jreg": "unavailable", "Root K value": "unavailable"}
    score = sum((Fraction(len(a & b), len(a | b)) if a | b else Fraction(0)
                 for a, b in combinations(supports, 2)), Fraction(0)) / (pairs + 1)
    raw = len(seen) * (1 - score)
    k = (2 * raw.numerator + raw.denominator) // (2 * raw.denominator)
    values["Root K Jreg"] = str(score)
    values["Root K value"] = str(min(len(seen), max(1, k)) if seen else 0)
    return values


def check(solver, path, large=False):
    features = expected(path)
    models = count_models(path)
    options = [(0, OFF, False)]
    for cache in (0, 20):
        options.append((cache, "1:2:3:4:7:8:9:10" if large else "", True))
        options.append((cache, "1:2:3:4:6:7:8:9:10", False))
        options.append((cache, "1:2:3:4:5:7:8:9:10", False))
    for cache, ablation, uses_k in options:
        label = f"{path.name}/cache={cache}/ablation={ablation}"
        result = subprocess.run([str(solver), "-heuristic=legacy", "-vs=0",
                                 f"-cache-max-cells={cache}", f"-ablation={ablation}", str(path)],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                check=False, timeout=30)
        if count(result, label) != models:
            raise AssertionError(f"{label}: K scheduling changed the exact model count")
        stats = dict(re.findall(r"^c o (Root K.*?)\s+=\s+(.*?)\s*$", result.stdout, re.MULTILINE))
        if not uses_k:
            if stats:
                raise AssertionError(f"{label}: computed K without both coefficient rules")
            continue
        for name, value in features.items():
            if stats.get(name) != value:
                raise AssertionError(f"{label}: {name}={stats.get(name)}, expected {value}")
        for name in ("Root K work", "Root K entries"):
            if int(stats[name]) < 0:
                raise AssertionError(f"{label}: invalid operation or storage counter")
        seconds = float(stats["Root K seconds"])
        if not math.isfinite(seconds) or seconds < 0:
            raise AssertionError("invalid root K time")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    cases = Path(__file__).resolve().parent / "cases"
    for name in ("cs_reason.opb", "signed_equality.opb", "rpr_opposite_guarded.opb"):
        check(solver, cases / name)
    formulas = [
        "* #variable= 4 #constraint= 3\n+1 x1 +1 x2 >= 1 ;\n"
        "+1 x2 +1 x3 >= 1 ;\n+1 x2 +1 x4 >= 1 ;\n",
        "* #variable= 8 #constraint= 99\n0 x8 >= 0 ;\n"
        "+2 x1 +3 ~x1 +1 x2 = 2 ;\n+3 x2 -1 x2 +1 x1 <= 3 ;\n"
        "+1 x3 +1 ~x3 >= 1 ;\n>= 0 ;\n= 0 ;\n",
        "* #variable= 3 #constraint= 2\n+1 x1 +1 x2 +1 x3 >= 1 ;\n"
        "+1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n",
        "* #variable= 4 #constraint= 2\n+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n",
        "* #variable= 0 #constraint= 0\n",
        "* #variable= 4 #constraint= 0\n",
        "* #variable= 3 #constraint= 1\n0 x1 >= 1 ;\n",
    ]
    rng = random.Random(120217)
    for _ in range(10):
        rows = []
        for _ in range(rng.randint(1, 6)):
            terms = [f"{rng.randint(-3, 4):+d} {rng.choice(('', '~'))}x{rng.randint(1, 5)}"
                     for _ in range(rng.randint(1, 7))]
            rows.append(" ".join(terms) + f" {rng.choice(('>=', '<=', '='))} {rng.randint(-3, 7)} ;\n")
        formulas.append(f"* #variable= 5 #constraint= {len(rows)}\n" + "".join(rows))
    with tempfile.TemporaryDirectory(prefix="pbmc-root-k-") as directory:
        path = Path(directory) / "input.opb"
        for formula in formulas:
            path.write_text(formula)
            check(solver, path)
        path.write_text("* #variable= 2 #constraint= 700\n" + "+1 x1 +1 x2 >= 1 ;\n" * 700)
        check(solver, path, large=True)
    print("Independent root Jaccard/K and exact-MC oracles, three caches and full scans passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
