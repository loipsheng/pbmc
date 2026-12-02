#!/usr/bin/env python3
"""Signed RPR intervals and real count_main conflict/rollback integration."""

from __future__ import annotations

import argparse
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models
from run_gate_4b import count, stat


OFF = "1:2:3:4:5:6:7:8:9:10:11:12"
RPR = "1:2:3:4:5:6:8:9:10:11:12"


def run(solver, path, cache, ablation, *options):
    return subprocess.run(
        [str(solver), "-no-td", "-mode=0", "-inprocess", "-vs=0",
         f"-simp-cache={cache}", f"-ablation={ablation}", *options, str(path)],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
        timeout=60,
    )


def check(solver, path, conflict=None, *options):
    expected = count_models(path)
    for cache in ("legacy", "bypass", "residual"):
        for ablation in (OFF, RPR, ""):
            label = f"{path.name}/{cache}/{ablation or 'full'}"
            result = run(solver, path, cache, ablation, *options)
            actual = count(result, label)
            if actual != expected:
                raise AssertionError(f"{label}: count={actual}, oracle={expected}")
            if ablation == RPR and conflict is not None:
                found = stat(result.stdout, "RPR conflicts", label)
                if bool(found) != conflict:
                    raise AssertionError(f"{label}: RPR conflicts={found}")
                if stat(result.stdout, "simplification conflict", label) != found:
                    raise AssertionError(f"{label}: conflict dispatcher was not exercised")
                if conflict and expected > 0 and stat(result.stdout, "decisions", label) == 0:
                    raise AssertionError(f"{label}: expected a nonroot conflict")
                if conflict and path.stem == "root":
                    if stat(result.stdout, "decisions", label) != 0 or found != 1:
                        raise AssertionError(f"{label}: root conflict did not close directly")
                    if stat(result.stdout, "Overlay changes", label) != 0:
                        raise AssertionError(f"{label}: root conflict rewrote a premise")


def random_pair(rng):
    n = rng.randint(4, 7)
    coefficients = [rng.randint(1, 5) for _ in range(n)]
    signs = [rng.choice((False, True)) for _ in range(n)]
    total = sum(coefficients)
    lower, upper = rng.randint(1, total), rng.randint(0, total - 1)
    rows = []
    for opposite, rhs in ((False, lower), (True, total - upper)):
        scale = rng.randint(1, 4)
        terms = []
        rhs *= scale
        for variable, (coefficient, sign) in enumerate(zip(coefficients, signs), 1):
            coefficient *= scale
            sign ^= opposite
            if rng.choice((False, True)):
                rhs -= coefficient
                coefficient = -coefficient
                sign = not sign
            terms.append(f"{coefficient:+d} {'~' if sign else ''}x{variable}")
        rng.shuffle(terms)
        rows.append(" ".join(terms) + f" >= {rhs} ;\n")
    return f"* #variable= {n} #constraint= 2\n" + "".join(rows)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    lhs = "+1 ~x1 +1 x2 +1 ~x3 +1 x4 +1 x5"
    opposite = "+1 x1 +1 ~x2 +1 x3 +1 ~x4 +1 ~x5"
    guarded = (
        "+3 ~x1 +1 x2 +1 x3 +1 x4 +1 x5 +1 x6 >= 3 ;\n"
        "+3 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 +1 ~x6 >= 3 ;\n"
        "+1 x1 +1 x7 = 1 ;\n"
    )
    cases = {
        "root": (f"* #variable= 5 #constraint= 2\n{lhs} >= 3 ;\n{opposite} >= 3 ;\n", True),
        "meet": (f"* #variable= 5 #constraint= 2\n{lhs} >= 3 ;\n{opposite} >= 2 ;\n", False),
        "interval": (f"* #variable= 5 #constraint= 2\n{lhs} >= 2 ;\n{opposite} >= 2 ;\n", False),
        "equality": (f"* #variable= 5 #constraint= 1\n{lhs} = 3 ;\n", False),
        "equality_gcd": ("* #variable= 5 #constraint= 1\n"
                         "+2 ~x1 +2 x2 +2 ~x3 +2 x4 +2 x5 = 5 ;\n", True),
        "different_coefficients": ("* #variable= 5 #constraint= 2\n"
                                   "+2 x1 +1 x2 +1 x3 +1 x4 +1 x5 >= 3 ;\n"
                                   "+1 ~x1 +2 ~x2 +1 ~x3 +1 ~x4 +1 ~x5 >= 4 ;\n", False),
        "guarded": ("* #variable= 7 #constraint= 3\n" + guarded, True),
        "product": ("* #variable= 9 #constraint= 4\n" + guarded +
                    "+1 x8 +1 x9 >= 1 ;\n", True),
    }
    with tempfile.TemporaryDirectory(prefix="pbmc-opposite-") as directory:
        root = Path(directory)
        for name, (formula, conflict) in cases.items():
            path = root / f"{name}.opb"
            path.write_text(formula)
            check(solver, path, conflict)

        # Use the existing score-file interface to visit the outer gate first.
        path = root / "nested.opb"
        path.write_text(
            "* #variable= 10 #constraint= 4\n" +
            guarded.replace("+3 ~x1", "+3 ~x10 +3 ~x1") +
            "+1 ~x10 +1 x8 +1 x9 >= 1 ;\n"
        )
        scores = root / "nested.score"
        scores.write_text("1 10\n10 1000\n")
        check(solver, path, True, f"-varscore={scores}")

        rng = random.Random(0x4B202612)
        for index in range(32):
            path = root / f"random_{index:02d}.opb"
            path.write_text(random_pair(rng))
            check(solver, path)
    print("Signed RPR full-pipeline/cache/independent exact-MC checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
