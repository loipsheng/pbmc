#!/usr/bin/env python3
"""Gate 3C cardinality residual-commit integration tests."""

from __future__ import annotations

import argparse
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models


_EXACT_COUNT = re.compile(r"^c s exact arb int ([0-9]+)$", re.MULTILINE)
_STABLE_STATS = (
    "conflicts",
    "decisions",
    "Components",
    "Split",
    "Cache lookup",
    "Cache hit",
    "Cache insert",
    "Cache reduce",
    "backjumps",
    "chronological backs",
)


def run(
    solver: Path, instance: Path, cache: str, ablation: str
) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            str(solver), "-verb=2",
            "-no-td",
            "-mode=0",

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


def stable(output: str, label: str) -> dict[str, str]:
    result = {}
    for name in _STABLE_STATS:
        match = re.search(
            rf"^c o {re.escape(name)}\s+=\s+(.+?)\s*$", output, re.MULTILINE
        )
        if match is None:
            raise AssertionError(f"{label}: missing statistic {name}\n{output}")
        result[name] = match.group(1)
    return result


def check_case(
    solver: Path,
    instance: Path,
    cache: str = "residual",
    require_commit: bool = False,
) -> None:
    expected = count_models(instance)
    empty = run(solver, instance, cache, "1:2:3:4:5:6:7:8:9:10")
    card = run(solver, instance, cache, "1:2:3:5:6:7:8:9:10")
    values = (count(empty, "empty"), count(card, "Cardinality"))
    if values != (expected, expected):
        raise AssertionError(f"{instance.name}: counts={values}, oracle={expected}")
    if cache == "legacy" and stable(empty.stdout, "empty") != stable(
        card.stdout, "Cardinality"
    ):
        raise AssertionError(
            f"{instance.name}: legacy view-only cardinality changed the search"
        )
    if (
        "c o simplification ablation = BICP, SB-LP, CS+GCD, Cardinality, SC, SC-LP, RPR, RSR, RUP, RIR-LP"
        not in empty.stdout
    ):
        raise AssertionError("empty simplifier ablation was not reported")
    if "c o simplification ablation = BICP, SB-LP, CS+GCD, SC, SC-LP, RPR, RSR, RUP, RIR-LP" not in card.stdout:
        raise AssertionError("Cardinality-only ablation was not reported")
    if stat(empty.stdout, "Cardinality calls", "empty") != 0:
        raise AssertionError("ablated Cardinality was called")
    if (stat(card.stdout, "Cardinality calls", "Cardinality") == 0 and
            stat(card.stdout, "BRS open", "Cardinality") > 0):
        raise AssertionError("enabled Cardinality was not called")
    commits = stat(card.stdout, "Cardinality commits", "Cardinality")
    if cache == "legacy" and commits != 0:
        raise AssertionError("legacy Cardinality published an overlay")
    if cache != "legacy" and require_commit and commits == 0:
        raise AssertionError(
            f"{cache}: Cardinality did not publish the required residual row"
        )


def random_opb(rng: random.Random, index: int) -> str:
    variable_count = rng.randint(2, 7)
    constraints = []
    for _ in range(rng.randint(1, 8)):
        variables = rng.sample(
            range(1, variable_count + 1), rng.randint(1, variable_count)
        )
        terms = []
        for variable in variables:
            coefficient = rng.choice((-9, -6, -4, -3, -2, -1, 1, 2, 3, 4, 6, 9))
            literal = f"{'~' if rng.choice((False, True)) else ''}x{variable}"
            terms.append(f"{coefficient:+d} {literal}")
        comparator = rng.choice((">=", ">=", "<=", "="))
        rhs = rng.choice((-10, -7, -4, -1, 1, 4, 7, 10))
        constraints.append(f"{' '.join(terms)} {comparator} {rhs} ;")
    return (
        f"* #variable= {variable_count} #constraint= {len(constraints)}\n"
        f"* deterministic random Gate 3C case {index}\n"
        + "\n".join(constraints)
        + "\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    args = parser.parse_args()
    solver = args.solver.resolve()
    cases = Path(__file__).resolve().parent / "cases"

    for filename in (
        "or_ge.opb",
        "less_equal.opb",
        "equality_one.opb",
        "signed_equality.opb",
        "two_components.opb",
        "backjump_without_lit.opb",
    ):
        check_case(solver, cases / filename)

    for cache in ("legacy", "bypass", "residual"):
        check_case(solver, cases / "two_components.opb", cache)

    rng = random.Random(0x3C2026)
    accepted = 0
    attempts = 0
    with tempfile.TemporaryDirectory(prefix="pbmc-gate3c-") as directory:
        root = Path(directory)
        commit = root / "commit.opb"
        commit.write_text(
            "* #variable= 7 #constraint= 3\n"
            "+3 x1 +3 x2 +2 x3 +1 x5 >= 5 ;\n"
            "+1 x5 +1 x6 >= 1 ;\n"
            "+1 x5 +1 x7 >= 1 ;\n"
        )
        check_case(solver, commit, "legacy")
        check_case(solver, commit, "bypass", require_commit=True)
        check_case(solver, commit, "residual", require_commit=True)

        while accepted < 20 and attempts < 600:
            attempts += 1
            instance = root / f"random_{accepted:02d}.opb"
            instance.write_text(random_opb(rng, attempts))
            if count_models(instance) == 0:
                continue
            check_case(solver, instance)
            accepted += 1
    if accepted != 20:
        raise AssertionError("could not generate enough random exact-MC cases")

    print("Gate 3C cardinality residual-commit exactness tests passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
