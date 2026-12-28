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
_OFF = "1:2:3:4:5:6:7:8:9:10"
_RIRLP = "1:2:3:4:5:6:7:8:9"


def run(
    solver: Path, instance: Path, cache: int, ablation: str, heuristic: str = "legacy"
) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            str(solver),
            f"-heuristic={heuristic}",

            f"-cache-max-cells={cache}",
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
    cache: int = 20,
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
    if stat(rirlp.stdout, "RIR-LP commits", "RIR-LP") == 0:
        raise AssertionError(f"{instance.name}: GLPK candidate was not committed")
    commits = stat(rirlp.stdout, "RIR-LP commits", "RIR-LP")
    if require_commit and commits == 0:
        raise AssertionError(f"{cache}: RIR-LP did not remove its exact candidate")
    if "RIR-LP budgets" in rirlp.stdout:
        raise AssertionError("obsolete simplification quota is still reported")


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
    cases = Path(__file__).with_name("cases")
    with tempfile.TemporaryDirectory(prefix="pbmc-gate5-lp3-") as directory:
        root = Path(directory)
        root_conflict = cases / "rpr_opposite_root.opb"
        guarded = root / "guarded_above_k.opb"
        rows = (cases / "rpr_opposite_guarded.opb").read_text().splitlines()[1:]
        # A duplicate preserves the model set and lowers K from 5 to 4, so the
        # guarded child with five unassigned variables still exercises RIR-LP.
        guarded.write_text("* #variable= 7 #constraint= 4\n" + "\n".join([*rows, rows[0]]) + "\n")
        for rule, ablation, instance in (
            ("SB-LP", "1:3:4:5:6:7:8:9:10", root_conflict),
            ("RIR-LP", _RIRLP, root_conflict),
            ("RIR-LP", _RIRLP, guarded),
        ):
            expected = count_models(instance)
            for cache in (0, 20):
                result = run(solver, instance, cache, ablation, "wdeg")
                label = f"{rule}/{instance.name}"
                if count(result, label) != expected or stat(result.stdout, f"{rule} conflicts", label) != 1:
                    raise AssertionError(f"{label}: expected one exact LP conflict and count {expected}")
                if stat(result.stdout, "conflicts", label) != 1 or "Heuristic weights     = updates 2, unmapped 0" not in result.stdout:
                    raise AssertionError(f"{label}: LP conflict or weights not dispatched")
                if (stat(result.stdout, "Select_variable count", label) == 0) != (expected == 0):
                    raise AssertionError(f"{label}: conflict occurred at the wrong search scope")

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

        for fixed in ("x5", "~x5"):
            instance = root / f"fixed_{fixed}.opb"
            formula = formulas["redundant.opb"].replace(
                "#variable= 4 #constraint= 5", "#variable= 5 #constraint= 6"
            ).replace(">= 1", f"+1 {fixed} >= 2")
            instance.write_text(formula + f"+1 {fixed} >= 1 ;\n")
            check_case(solver, instance)

        for sat in (False, True):
            instance = root / f"all_fixed_{sat}.opb"
            instance.write_text(
                "* #variable= 2 #constraint= 3\n"
                "+1 x1 >= 1 ;\n+1 ~x2 >= 1 ;\n"
                f"+1 x1 +1 x2 >= {1 if sat else 2} ;\n"
            )
            expected = count_models(instance)
            if expected != int(sat):
                raise AssertionError("all-fixed fixture has the wrong model count")
            for cache in (0, 20):
                for ablation in (_OFF, _RIRLP):
                    result = run(solver, instance, cache, ablation)
                    if count(result, "all fixed") != expected or "GLP_EBOUND" in result.stdout:
                        raise AssertionError(f"{instance.name}: {result.stdout}")

        for cache in (0, 20):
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
