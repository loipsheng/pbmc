#!/usr/bin/env python3
"""Gate 2E residual component-cache exactness and lifecycle tests."""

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


def run(solver: Path, instance: Path, mode: str, *options: str) -> subprocess.CompletedProcess:
    return subprocess.run(
        [
            str(solver), "-verb=2",
            "-no-td",
            "-mode=0",

            f"-simp-cache={mode}",
            *options,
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
        rf"^c o {re.escape(name)}\s+=\s+([0-9]+)\s*$", output, re.MULTILINE
    )
    if match is None:
        raise AssertionError(f"{label}: missing {name}\n{output}")
    return int(match.group(1))


def check_case(solver: Path, instance: Path, *options: str) -> None:
    if not any(option.startswith("-ablation=") for option in options):
        options = ("-ablation=2:3:4:5:6:7:8:9:10", *options)
    expected = count_models(instance)
    results = {
        mode: run(solver, instance, mode, *options)
        for mode in ("legacy", "bypass", "residual")
    }
    values = tuple(count(results[mode], mode) for mode in results)
    if values != (expected, expected, expected):
        raise AssertionError(f"{instance.name}: counts={values}, oracle={expected}")
    for mode, result in results.items():
        if f"c o Cache mode            = {mode}" not in result.stdout:
            raise AssertionError(f"{mode}: cache mode was not reported")
        if mode != "legacy":
            # Mandatory BRS publishes reversible satisfied-row removals.
            changes = stat(result.stdout, "Overlay changes", mode)
            undos = stat(result.stdout, "Overlay undos", mode)
            rows = stat(result.stdout, "Overlay rows", mode)
            if undos > changes or rows > changes - undos:
                raise AssertionError(f"{mode}: invalid BRS overlay lifetime")
            if stat(result.stdout, "Overlay next revision", mode) != changes + 1:
                raise AssertionError(f"{mode}: invalid BRS overlay revision")
            continue
        for name in (
            "Overlay rows",
            "Overlay undo depth",
            "Overlay changes",
            "Overlay undos",
        ):
            if stat(result.stdout, name, mode) != 0:
                raise AssertionError(f"{mode}: empty overlay changed state")
        if stat(result.stdout, "Overlay next revision", mode) != 1:
            raise AssertionError(f"{mode}: empty overlay consumed a revision")
        if stat(result.stdout, "Overlay next transaction", mode) != 1:
            raise AssertionError(f"{mode}: empty overlay consumed a transaction")
    residual = results["residual"].stdout
    for name in (
        "Cache lookup",
        "Cache hit",
        "Cache insert",
        "Cache reduce",
        "Template request",
        "Template reuse",
        "Template wake",
        "Template reclaim",
    ):
        stat(residual, name, "residual")
    baseline = run(solver, instance, "residual", *options,
                   "-no-cache-key-single-sort", "-cache-key-profile")
    if count(baseline, "two-sort") != expected:
        raise AssertionError(f"{instance.name}: two-sort count differs from oracle")
    if "c o Cache key order       = two-sort" not in baseline.stdout:
        raise AssertionError("two-sort baseline was not selected")
    # Hits/inserts must agree when these small cases do not force eviction.
    # Probe counts may differ: the first missing template stops a lookup.
    for name in ("Cache lookup", "Cache hit", "Cache insert", "Cache reduce"):
        if stat(residual, name, "single-sort") != stat(baseline.stdout, name, "two-sort"):
            raise AssertionError(f"{instance.name}: {name} differs between sort modes")
    # Admission is a performance policy; rejected states must still preserve
    # traversal/pollution bookkeeping and the exact answer in either cache.
    for limit in (1, 20):
        for mode in ("legacy", "residual"):
            capped = run(solver, instance, mode, *options, f"-cache-max-cells={limit}",
                         "-cache-max-age-inserts=1")
            if count(capped, f"{mode}/cells={limit}") != expected:
                raise AssertionError(f"{instance.name}: admission changed the exact count")


def random_opb(rng: random.Random, index: int) -> str:
    variable_count = rng.randint(2, 7)
    constraints = []
    for _ in range(rng.randint(1, 8)):
        variables = rng.sample(
            range(1, variable_count + 1), rng.randint(1, variable_count)
        )
        terms = []
        for variable in variables:
            coefficient = rng.choice((-7, -4, -2, -1, 1, 2, 4, 7))
            literal = f"{'~' if rng.choice((False, True)) else ''}x{variable}"
            terms.append(f"{coefficient:+d} {literal}")
        comparator = rng.choice((">=", ">=", "<=", "="))
        rhs = rng.choice((-8, -5, -3, -1, 1, 3, 5, 8))
        constraints.append(f"{' '.join(terms)} {comparator} {rhs} ;")
    return (
        f"* #variable= {variable_count} #constraint= {len(constraints)}\n"
        f"* deterministic random Gate 2E case {index}\n"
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
        check_case(solver, cases / filename, "-vs=0")

    check_case(
        solver,
        cases / "backjump_without_lit.opb",
        "-ablation=1:2:3:4:5:6:7:8:9:10",
        "-vs=0",
        "-bjthd=0.99",
    )
    check_case(
        solver,
        cases / "backjump_without_lit.opb",
        "-ablation=1:2:3:4:5:6:7:8:9:10",
        "-vs=0",
        "-no-bj",
    )

    rng = random.Random(0x2E2026)
    accepted = 0
    attempts = 0
    with tempfile.TemporaryDirectory(prefix="pbmc-gate2e-") as directory:
        root = Path(directory)
        while accepted < 30 and attempts < 800:
            attempts += 1
            instance = root / f"random_{accepted:02d}.opb"
            instance.write_text(random_opb(rng, attempts))
            expected = count_models(instance)
            if expected == 0:
                continue
            check_case(solver, instance, "-vs=0")
            # Enable all simplifiers as well: CS/SC may change both LHS and
            # gap, while admission can reject an ancestor and admit children.
            for limit in (0, 1, 20):
                for age in (0, 1):
                    changed_rows = run(solver, instance, "residual", "-vs=0",
                                       f"-cache-max-cells={limit}",
                                       f"-cache-max-age-inserts={age}")
                    if count(changed_rows, f"live-overlay/cells={limit}/age={age}") != expected:
                        raise AssertionError(f"{instance.name}: live-overlay cache count differs")
            accepted += 1
    if accepted != 30:
        raise AssertionError("could not generate enough random exact-MC cases")

    two_components = run(
        solver, cases / "two_components.opb", "residual", "-cs=1",
        "-ablation=2:3:4:5:6:7:8:9:10", "-vs=0"
    )
    if stat(two_components.stdout, "Cache insert", "two-components") == 0:
        raise AssertionError("residual cache did not store a component")
    if stat(two_components.stdout, "Template reuse", "two-components") == 0:
        raise AssertionError("residual cache did not reuse a row template")

    print("Gate 2E residual component-cache exactness tests passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
