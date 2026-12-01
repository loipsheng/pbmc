#!/usr/bin/env python3
"""Gate 5-LP-2 joint-helper SC-LP exact-MC tests."""

from __future__ import annotations

import argparse
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models, satisfying_assignments


_EXACT_COUNT = re.compile(r"^c s exact arb int ([0-9]+)$", re.MULTILINE)
_OFF = "1:2:3:4:5:6:7:8:9:10:11:12:13"
_SCLP = "1:2:3:4:5:6:7:8:9:10:11:13"


def run(solver: Path, instance: Path, cache: str, ablation: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            str(solver),
            "-no-td",
            "-mode=0",
            "-inprocess",
            f"-simp-cache={cache}",
            f"-ablation={ablation}",
            "-vs=0",
            str(instance),
        ],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
    )


def count(result: subprocess.CompletedProcess, label: str) -> int:
    if result.returncode != 0:
        raise AssertionError(f"{label}: exited {result.returncode}\n{result.stdout}")
    match = _EXACT_COUNT.search(result.stdout)
    if match is None:
        raise AssertionError(f"{label}: exact count missing\n{result.stdout}")
    return int(match.group(1))


def stat(output: str, name: str, label: str) -> int:
    match = re.search(
        rf"^c o {re.escape(name)}\s+=\s+([0-9]+)", output, re.MULTILINE
    )
    if match is None:
        raise AssertionError(f"{label}: missing statistic {name}\n{output}")
    return int(match.group(1))


def check_case(
    solver: Path,
    instance: Path,
    cache: str = "residual",
    require_commit: bool = True,
) -> None:
    expected = count_models(instance)
    off = run(solver, instance, cache, _OFF)
    sclp = run(solver, instance, cache, _SCLP)
    values = (count(off, "off"), count(sclp, "SC-LP"))
    if values != (expected, expected):
        raise AssertionError(f"{instance.name}: counts={values}, oracle={expected}")
    if stat(off.stdout, "SC-LP calls", "off") != 0:
        raise AssertionError("ablated SC-LP was called")
    if stat(sclp.stdout, "SC-LP calls", "SC-LP") == 0:
        raise AssertionError("enabled SC-LP was not called")
    if stat(sclp.stdout, "SC-LP candidates", "SC-LP") == 0:
        raise AssertionError(f"{instance.name}: GLPK produced no lower bound candidate")
    if stat(sclp.stdout, "SC-LP exact passed", "SC-LP") == 0:
        raise AssertionError(f"{instance.name}: exact checker proved no lower bound")
    commits = stat(sclp.stdout, "SC-LP commits", "SC-LP")
    if cache == "legacy" and commits != 0:
        raise AssertionError("legacy SC-LP published an overlay")
    if cache != "legacy" and require_commit and commits == 0:
        raise AssertionError(f"{cache}: SC-LP did not commit its exact candidate")
    if stat(sclp.stdout, "SC-LP budgets", "SC-LP") != 0:
        raise AssertionError(f"{instance.name}: small case exhausted the SC-LP budget")


def joint_formula(flips: tuple[bool, bool, bool, bool], free: int = 0) -> str:
    literals = [
        f"{'~' if flipped else ''}x{index + 1}"
        for index, flipped in enumerate(flips)
    ]
    target, a, b, c = literals
    variables = 4 + free
    return (
        f"* #variable= {variables} #constraint= 4\n"
        f"+8 {target} +1 {a} +1 {b} +1 {c} >= 3 ;\n"
        f"+1 {a} +1 {b} >= 1 ;\n"
        f"+1 {a} +1 {c} >= 1 ;\n"
        f"+1 {b} +1 {c} >= 1 ;\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    args = parser.parse_args()
    solver = args.solver.resolve()

    with tempfile.TemporaryDirectory(prefix="pbmc-gate5-lp2-") as directory:
        root = Path(directory)
        formulas = {
            "joint.opb": joint_formula((False, False, False, False)),
            "negative.opb": joint_formula((True, True, False, True)),
            "less_equal.opb": (
                "* #variable= 4 #constraint= 4\n"
                "+8 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 <= 8 ;\n"
                "+1 ~x2 +1 ~x3 <= 1 ;\n"
                "+1 ~x2 +1 ~x4 <= 1 ;\n"
                "+1 ~x3 +1 ~x4 <= 1 ;\n"
            ),
            "equality.opb": (
                "* #variable= 5 #constraint= 4\n"
                "+3 x1 +1 x2 +1 x3 +1 x4 +1 x5 = 4 ;\n"
                "+1 x2 +1 x3 >= 1 ;\n"
                "+1 x2 +1 x4 >= 1 ;\n"
                "+1 x3 +1 x4 >= 1 ;\n"
            ),
        }
        for filename, formula in formulas.items():
            (root / filename).write_text(formula)
            check_case(solver, root / filename)

        for cache in ("legacy", "bypass", "residual"):
            check_case(solver, root / "joint.opb", cache=cache)

        before = root / "model_before.opb"
        after = root / "model_after.opb"
        before.write_text(formulas["joint.opb"])
        after.write_text(formulas["joint.opb"].replace("+8 x1", "+1 x1"))
        if set(satisfying_assignments(before)) != set(satisfying_assignments(after)):
            raise AssertionError("joint SC-LP coefficient rewrite changed the model set")

        rng = random.Random(0x5C1F)
        for index in range(12):
            instance = root / f"random_{index:02d}.opb"
            instance.write_text(
                joint_formula(
                    tuple(bool(rng.getrandbits(1)) for _ in range(4)),
                    free=rng.randrange(0, 4),
                )
            )
            check_case(solver, instance)

    print("Gate 5-LP-2 SC-LP exactness tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
