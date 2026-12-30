#!/usr/bin/env python3
"""Native conflict failure/attachment regressions, with default backjumping."""

from __future__ import annotations

import argparse
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models
from run_gate_0b import random_opb
from run_gate_4b import count, stat
from run_rpr_opposite import OFF


def check(solver, path, *extra):
    expected = count_models(path)
    native = ("-ablation=1:2:3:4:5:6:7:8:9:10",)
    configurations = [native, (*native, "-no-bj"), (*native, "-bjthd=0.99")]
    configurations += [
        (f"-cache-max-cells={cache}", f"-ablation={OFF}")
        for cache in (0, 20)
    ]
    configurations += [("-cache-max-cells=20",),
                       ("-cache-max-cells=20", "-no-bj")]
    for options in configurations:
        label = f"{path.name}/{' '.join(options)}"
        result = subprocess.run(
            [str(solver), "-heuristic=legacy", "-vs=0", *options, *extra, str(path)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
            timeout=15, check=False,
        )
        actual = count(result, label)
        if actual != expected:
            raise AssertionError(f"{label}: count={actual}, oracle={expected}\n{path.read_text()}")
        if path.stem == "backjump_without_lit" and options == (*native, "-no-bj"):
            if stat(result.stdout, "backjumps", label) != 0:
                raise AssertionError("nonchronological jump despite -no-bj")
            if not stat(result.stdout, "chronological attached", label):
                raise AssertionError("no learned constraint attached under -no-bj")
        if path.stem == "rpr_opposite_root" and options == native:
            if stat(result.stdout, "analysis fallbacks", label) == 0:
                raise AssertionError("root UNSAT did not exercise failed-analysis fallback")
            if stat(result.stdout, "backjumps", label) != 0:
                raise AssertionError("chronological fallback was counted as a backjump")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    cases = Path(__file__).resolve().parent / "cases"
    for name in ("rpr_opposite_root.opb", "rpr_opposite_guarded.opb",
                 "backjump_without_lit.opb", "two_components.opb", "signed_equality.opb"):
        check(solver, cases / name)

    with tempfile.TemporaryDirectory(prefix="pbmc-native-conflict-") as directory:
        root = Path(directory)
        body = (cases / "rpr_opposite_guarded.opb").read_text().split("\n", 1)[1]
        path = root / "product.opb"
        path.write_text("* #variable= 9 #constraint= 4\n" + body + "+1 x8 +1 x9 >= 1 ;\n")
        check(solver, path)
        path = root / "nested.opb"
        path.write_text("* #variable= 10 #constraint= 6\n" +
                        body.replace("+3 ~x1", "+3 ~x10 +3 ~x1") +
                        "+1 ~x10 +1 x8 +1 x9 >= 1 ;\n"
                        "+1 ~x10 +1 x8 +1 ~x9 >= 1 ;\n"
                        "+1 ~x10 +1 ~x8 +1 x9 >= 1 ;\n")
        check(solver, path)

        for n in range(3, 8):
            positive = " ".join(f"+1 x{v}" for v in range(1, n + 1))
            negative = " ".join(f"+1 ~x{v}" for v in range(1, n + 1))
            path = root / f"unsat_{n}.opb"
            path.write_text(f"* #variable= {n + 2} #constraint= 3\n"
                            f"{positive} >= {n // 2 + 1} ;\n"
                            f"{negative} >= {(n + 1) // 2} ;\n"
                            f"+1 x{n + 1} +1 x{n + 2} >= 1 ;\n")
            check(solver, path)

        path = root / "subset_hole.opb"
        path.write_text("* #variable= 5 #constraint= 1\n"
                        "+4 x1 +4 ~x2 +4 x3 +7 x4 +7 ~x5 = 9 ;\n")
        check(solver, path)

        # Include UNSAT and trivial cases; no SAT-only acceptance filter.
        rng = random.Random(0x20261202)
        zero = nonzero = 0
        for index in range(64):
            path = root / f"random_{index:02d}.opb"
            formula = random_opb(rng, index)
            if index % 3 == 0:
                formula = formula.replace(">=", "<=", 1)
            path.write_text(formula)
            if count_models(path) == 0:
                zero += 1
            else:
                nonzero += 1
            check(solver, path)
        if zero == 0 or nonzero == 0:
            raise AssertionError("random set must cover SAT and UNSAT")
    print(f"Native conflict default/no-bj/cache/oracle passed; random SAT={nonzero}, UNSAT={zero}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
