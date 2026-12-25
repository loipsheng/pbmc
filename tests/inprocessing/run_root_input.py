#!/usr/bin/env python3
"""Original-input feature oracle, independent of preprocessing and counting."""

from __future__ import annotations

import argparse
import math
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models, parse_opb
from run_gate_4b import count, stat


def expected_features(path):
    declared, rows = parse_opb(path)
    seen, active, degrees = set(), set(), {}
    nnz = terms = empty = maximum = peak = 0
    for row in rows:
        net = {}
        terms += len(row.terms)
        for term in row.terms:
            seen.add(term.variable)
            net[term.variable] = net.get(term.variable, 0) + (
                -term.coefficient if term.negated else term.coefficient
            )
        support = {variable for variable, coefficient in net.items() if coefficient != 0}
        active.update(support)
        for variable in support:
            degrees[variable] = degrees.get(variable, 0) + 1
        nnz += len(support)
        empty += not support
        maximum = max(maximum, len(support))
        peak = max(peak, len(seen) + len(net))
    return {
        "Root declared vars": declared,
        "Root declared rows": int(re.search(r"#constraint=\s*(\d+)", path.read_text())[1]),
        "Root parsed vars": len(seen),
        "Root active vars": len(active),
        "Root parsed rows": len(rows),
        "Root equalities": sum(row.comparator == "=" for row in rows),
        "Root input terms": terms,
        "Root nonzeros": nnz,
        "Root incidence wedges": sum(d * (d - 1) // 2 for d in degrees.values()),
        "Root empty supports": empty,
        "Root max support": maximum,
        "Root max degree": max(degrees.values(), default=0),
        "Root feature entries": peak,
        "Root mean degree": nnz / len(seen) if seen else 0.0,
        "Root density": nnz / len(seen) / len(rows) if seen and rows else 0.0,
    }


def check(solver, path):
    expected = expected_features(path)
    models = count_models(path)
    for options in (("-ablation=1:2:3:4:5:6:7:8:9:10",),
                    ("-cache-max-cells=20",),
                    ("-cache-max-cells=0",),
                    ("-cache-max-cells=20",)):
        label = f"{path.name}/{' '.join(options)}"
        result = subprocess.run(
            [str(solver), "-heuristic=legacy", "-vs=0", *options, str(path)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            check=False, timeout=30,
        )
        if count(result, label) != models:
            raise AssertionError(f"{label}: feature collection changed exact MC")
        for name, value in expected.items():
            if isinstance(value, float):
                match = re.search(rf"^c o {re.escape(name)}\s+=\s+(\S+)",
                                  result.stdout, re.MULTILINE)
                if match is None or not math.isclose(float(match[1]), value, abs_tol=6e-7):
                    raise AssertionError(f"{label}: {name} != {value}")
            elif stat(result.stdout, name, label) != value:
                raise AssertionError(f"{label}: {name} != {value}")
        if stat(result.stdout, "Root feature bytes", label) <= 0:
            raise AssertionError("missing metadata storage size")
        match = re.search(r"^c o Root feature seconds\s+=\s+(\S+)",
                          result.stdout, re.MULTILINE)
        if match is None or float(match[1]) < 0:
            raise AssertionError("missing collection time")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    cases = Path(__file__).resolve().parent / "cases"
    for name in ("or_ge.opb", "equality_one.opb", "signed_equality.opb",
                 "negative_coefficient.opb", "rpr_opposite_root.opb",
                 "rpr_opposite_guarded.opb", "two_components.opb"):
        check(solver, cases / name)
    with tempfile.TemporaryDirectory(prefix="pbmc-root-input-") as directory:
        root = Path(directory)
        formulas = {
            "cancel": ("* #variable= 7 #constraint= 99\n"
                       "+2 x1 +3 ~x1 +1 x2 = 2 ;\n"
                       "+1 x2 +1 ~x2 >= 1 ;\n"
                       "0 x7 +2 x3 -2 x3 <= 0 ;\n"),
            "header_mismatch": ("* #variable= 7 #constraint= 99\n"
                                "+1 x1 +1 x2 >= 1 ;\n+2 x1 +2 x2 >= 2 ;\n"),
            "free": "* #variable= 3 #constraint= 0\n",
            "empty": "* #variable= 0 #constraint= 0\n",
            "zero_false": "* #variable= 3 #constraint= 1\n0 x1 >= 1 ;\n",
            "constant": "* #variable= 0 #constraint= 2\n>= 0 ;\n= 0 ;\n",
        }
        for name, formula in formulas.items():
            path = root / f"{name}.opb"
            path.write_text(formula)
            check(solver, path)
    print("Root original-input statistics and exact-MC oracle passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
