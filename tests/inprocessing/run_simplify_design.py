#!/usr/bin/env python3
"""Compare simplification profiles with exhaustive counts on signed weighted rows."""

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


def formula(rng: random.Random, index: int) -> str:
    n = rng.randint(4, 7)
    assignment = [rng.randrange(2) for _ in range(n)]
    constraints = []
    for row in range(rng.randint(2, 6)):
        variables = list(range(n)) if row == 0 else rng.sample(range(n), rng.randint(2, n))
        terms = [(rng.randint(1, 7), variable, bool(rng.randrange(2))) for variable in variables]
        if index % 3 == 0:
            # Canonicalization must also merge repeated/complementary literals.
            terms.append((rng.randint(1, 4), variables[0], bool(rng.randrange(2))))
        lhs = sum(a * (1 - assignment[v] if neg else assignment[v]) for a, v, neg in terms)
        comparator = rng.choice((">=", ">=", "<=", "="))
        if index % 2:
            rhs = rng.randint(1, sum(a for a, _, _ in terms) - 1)
        else:
            rhs = lhs + (rng.randint(0, 2) if comparator == "<=" else
                         -rng.randint(0, 2) if comparator == ">=" else 0)
        text = " ".join(f"+{a} {'~' if neg else ''}x{v + 1}" for a, v, neg in terms)
        constraints.append(f"{text} {comparator} {rhs} ;")
    return f"* #variable= {n} #constraint= {len(constraints)}\n" + "\n".join(constraints) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    args = parser.parse_args()
    solver = str(args.solver.resolve())
    profiles = {"RPR": {7}, "RSR": {8}, "SC": {6}, "normalize": {3, 4, 5},
                "all": set(range(1, 13))}
    rng = random.Random(0x20261215)
    checked = 0
    with tempfile.TemporaryDirectory(prefix="pbmc-simplify-design-") as directory:
        path = Path(directory) / "case.opb"
        for index in range(60):
            path.write_text(formula(rng, index))
            expected = count_models(path)
            for cache in ("legacy", "bypass", "residual"):
                for name, enabled in profiles.items():
                    disabled = ":".join(str(rule) for rule in range(1, 13) if rule not in enabled)
                    result = subprocess.run(
                        [solver, "-verb=2", "-no-td", "-mode=0", "-vs=0",
                         f"-simp-cache={cache}", f"-ablation={disabled}", str(path)],
                        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20,
                    )
                    match = re.search(r"^c s exact arb int (\d+)$", result.stdout, re.MULTILINE)
                    if result.returncode or match is None or int(match[1]) != expected:
                        raise AssertionError(
                            f"case {index}/{cache}/{name}: expected {expected}\n"
                            f"{path.read_text()}\n{result.stdout}"
                        )
                    checked += 1
    print(f"Simplification design: {checked} exhaustive-count comparisons passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
