#!/usr/bin/env python3
"""Gate 5-LP-3 RIR-LP exact redundancy tests."""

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
_RIRLP = "1:2:3:4:5:6:7:8:9:10:11:12"


def run(
    solver: Path, instance: Path, cache: str, ablation: str
) -> subprocess.CompletedProcess:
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
    rirlp = run(solver, instance, cache, _RIRLP)
    values = (count(off, "off"), count(rirlp, "RIR-LP"))
    if values != (expected, expected):
        raise AssertionError(f"{instance.name}: counts={values}, oracle={expected}")
    if stat(off.stdout, "RIR-LP calls", "off") != 0:
        raise AssertionError("ablated RIR-LP was called")
    if stat(rirlp.stdout, "RIR-LP calls", "RIR-LP") == 0:
        raise AssertionError("enabled RIR-LP was not called")
    if stat(rirlp.stdout, "RIR-LP candidates", "RIR-LP") == 0:
        raise AssertionError(f"{instance.name}: GLPK produced no redundancy candidate")
    if stat(rirlp.stdout, "RIR-LP exact passed", "RIR-LP") == 0:
        raise AssertionError(f"{instance.name}: exact checker proved no candidate")
    commits = stat(rirlp.stdout, "RIR-LP commits", "RIR-LP")
    if cache == "legacy" and commits != 0:
        raise AssertionError("legacy RIR-LP published an overlay")
    if cache != "legacy" and require_commit and commits == 0:
        raise AssertionError(f"{cache}: RIR-LP did not remove its exact candidate")
    if stat(rirlp.stdout, "RIR-LP budgets", "RIR-LP") != 0:
        raise AssertionError(f"{instance.name}: small case exhausted the RIR-LP budget")


def redundant_formula(flips: tuple[bool, bool, bool, bool], free: int = 0) -> str:
    literals = [
        f"{'~' if flipped else ''}x{index + 1}"
        for index, flipped in enumerate(flips)
    ]
    a, b, c, d = literals
    not_c = c[1:] if c.startswith("~") else f"~{c}"
    not_d = d[1:] if d.startswith("~") else f"~{d}"
    variables = 4 + free
    return (
        f"* #variable= {variables} #constraint= 5\n"
        f"+1 {a} +1 {b} >= 1 ;\n"
        f"+1 {a} +1 {b} +1 {c} +1 {d} >= 1 ;\n"
        f"+1 {a} +1 {b} +1 {c} +1 {not_d} >= 1 ;\n"
        f"+1 {a} +1 {b} +1 {not_c} +1 {d} >= 1 ;\n"
        f"+1 {a} +1 {b} +1 {not_c} +1 {not_d} >= 1 ;\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    args = parser.parse_args()
    solver = args.solver.resolve()

    with tempfile.TemporaryDirectory(prefix="pbmc-gate5-lp3-") as directory:
        root = Path(directory)
        formulas = {
            "redundant.opb": redundant_formula((False, False, False, False)),
            "negative.opb": redundant_formula((True, False, True, False)),
            "less_equal.opb": (
                "* #variable= 4 #constraint= 5\n"
                "+1 ~x1 +1 ~x2 <= 1 ;\n"
                "+1 ~x1 +1 ~x2 +1 ~x3 +1 ~x4 <= 3 ;\n"
                "+1 ~x1 +1 ~x2 +1 ~x3 +1 x4 <= 3 ;\n"
                "+1 ~x1 +1 ~x2 +1 x3 +1 ~x4 <= 3 ;\n"
                "+1 ~x1 +1 ~x2 +1 x3 +1 x4 <= 3 ;\n"
            ),
            "equality.opb": (
                "* #variable= 4 #constraint= 5\n"
                "+1 x1 +1 x2 = 1 ;\n"
                "+1 x1 +1 x2 +1 x3 +1 x4 >= 1 ;\n"
                "+1 x1 +1 x2 +1 x3 +1 ~x4 >= 1 ;\n"
                "+1 x1 +1 x2 +1 ~x3 +1 x4 >= 1 ;\n"
                "+1 x1 +1 x2 +1 ~x3 +1 ~x4 >= 1 ;\n"
            ),
        }
        for filename, formula in formulas.items():
            (root / filename).write_text(formula)
            check_case(solver, root / filename)

        for cache in ("legacy", "bypass", "residual"):
            check_case(solver, root / "redundant.opb", cache=cache)

        before = root / "model_before.opb"
        after = root / "model_after.opb"
        before.write_text(formulas["redundant.opb"])
        after.write_text(
            formulas["redundant.opb"].replace("+1 x1 +1 x2 >= 1 ;\n", "", 1)
        )
        if set(satisfying_assignments(before)) != set(satisfying_assignments(after)):
            raise AssertionError("RIR-LP target removal changed the exact model set")

        rng = random.Random(0x51A1F)
        for index in range(12):
            instance = root / f"random_{index:02d}.opb"
            instance.write_text(
                redundant_formula(
                    tuple(bool(rng.getrandbits(1)) for _ in range(4)),
                    free=rng.randrange(0, 4),
                )
            )
            check_case(solver, instance)

    print("Gate 5-LP-3 RIR-LP exactness tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
