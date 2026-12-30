#!/usr/bin/env python3
"""Signed RPR intervals and real count_main conflict/rollback integration."""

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
from run_gate_4b import count, stat


OFF = "1:2:3:4:5:6:7:8:9:10"
RPR = "1:2:3:4:5:6:8:9:10"


def run(solver, path, cache, ablation, *options, heuristic="legacy"):
    return subprocess.run(
        [str(solver), f"-heuristic={heuristic}", "-vs=0",
         f"-cache-max-cells={cache}", f"-ablation={ablation}", *options, str(path)],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
        timeout=60,
    )


def check(solver, path, conflict=None, *options):
    expected = count_models(path)
    for cache in (0, 20):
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
                if conflict and expected > 0 and stat(result.stdout, "Select_variable count", label) == 0:
                    raise AssertionError(f"{label}: expected a nonroot conflict")
                if conflict and path.stem == "root":
                    if stat(result.stdout, "Select_variable count", label) != 0 or found != 1:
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


def guarded_interval(rng):
    # Once the guards are false, primitive directions coincide. Their
    # coefficients need not be divisible by the GCD of the remaining terms.
    width, gates = rng.randint(4, 7), rng.randint(1, 2)
    extra = rng.choice((0, 0, 1, 2, 3))
    n = width + gates + extra
    ids = [v * rng.choice((-1, 1)) for v in rng.sample(range(1, n + 1), n)]
    weights = [rng.randint(1, 3) for _ in range(width)]
    lower = sum(weights) // 2 + 1
    upper = lower - rng.randint(0, 2)

    def lit(v):
        return f"{'~' if v < 0 else ''}x{abs(v)}"

    rows = []
    for sign, bound in ((1, lower), (-1, sum(weights) - upper)):
        scale = rng.randint(1, 4)
        rhs = bound * scale
        terms = [f"+{c * scale} {lit(v * sign)}" for v, c in zip(ids, weights)]
        for v in ids[width:width + gates]:
            terms.append(f"+{max(1, rhs - rng.randint(0, 2))} {lit(v)}")
        rng.shuffle(terms)
        rows.append(" ".join(terms) + f" >= {rhs} ;\n")
    if extra >= 2:
        rows.append(f"+1 {lit(ids[-1])} +1 {lit(ids[-2])} >= 1 ;\n")
    if extra % 2:
        rows.append(f"+1 {lit(ids[width])} +1 {lit(ids[width + gates])} = 1 ;\n")
    rng.shuffle(rows)
    return f"* #variable= {n} #constraint= {len(rows)}\n" + "".join(rows)


def check_guarded(solver, root, cases):
    rng = random.Random(20261229)
    profiles = (("-no-bj", 0, "-simp-learn", "legacy"),
                ("-bjthd=0.99", 512, "-simp-learn", "legacy"),
                ("-bjthd=0.99", 20, "-no-simp-learn", "legacy"),
                ("-bjthd=0.99", 512, "-simp-learn", "wdeg"))
    totals = dict.fromkeys(("learned", "pruned", "jumps", "attached"), 0)
    for index in range(cases):
        path = root / f"gates_{index}.opb"
        path.write_text(guarded_interval(rng))
        expected = count_models(path)
        for jump, cache, learn, heuristic in profiles:
            label = f"{path.name}/{jump}/{cache}/{learn}/{heuristic}"
            result = run(solver, path, cache, RPR, learn, jump,
                         "-cache-max-age-inserts=1", heuristic=heuristic)
            if count(result, label) != expected:
                raise AssertionError(f"{label}: expected {expected}\n{path.read_text()}")
            if "c o [Statistics]" in result.stdout:
                for name in totals:
                    totals[name] += stat(result.stdout, f"simplification {name}", label)
    print(f"Guarded intervals: {cases * len(profiles)} checks, {totals}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    parser.add_argument("--guarded-cases", type=int, default=32)
    args = parser.parse_args()
    solver = args.solver.resolve()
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

        # Two negative decisions yield the binary clause x2 or x3.
        path = root / "deferred_binary.opb"
        path.write_text("* #variable= 9 #constraint= 2\n"
                        "+4 x2 +4 x3 +1 x1 +1 x4 +1 x5 +1 x6 +1 x7 +1 x8 +1 x9 >= 4 ;\n"
                        "+4 x2 +4 x3 +1 ~x1 +1 ~x4 +1 ~x5 +1 ~x6 +1 ~x7 +1 ~x8 +1 ~x9 >= 4 ;\n")
        expected = count_models(path)
        for cache in (0, 512):
            for learn in ("-simp-learn", "-no-simp-learn"):
                result = run(solver, path, cache, RPR, learn, "-no-bj")
                label = f"{path.name}/{cache}/{learn}"
                if count(result, label) != expected:
                    raise AssertionError(f"{label}: lost models after promotion")
                if stat(result.stdout, "simplification attached", label) != int(learn == "-simp-learn"):
                    raise AssertionError(f"{label}: unexpected promotion count")

        # Give the outer gate higher residual frequency than the inner gate.
        path = root / "nested.opb"
        path.write_text(
            "* #variable= 10 #constraint= 6\n" +
            guarded.replace("+3 ~x1", "+3 ~x10 +3 ~x1") +
            "+1 ~x10 +1 x8 +1 x9 >= 1 ;\n"
            "+1 ~x10 +1 x8 +1 ~x9 >= 1 ;\n"
            "+1 ~x10 +1 ~x8 +1 x9 >= 1 ;\n"
        )
        check(solver, path, True)

        rng = random.Random(0x4B202612)
        for index in range(32):
            path = root / f"random_{index:02d}.opb"
            path.write_text(random_pair(rng))
            check(solver, path)

        # Same product with permuted variable IDs, complementations, row
        # order and holes in the declared universe. Holes are free bits.
        learned = 0
        for index in range(12):
            n = 9 + index % 4
            mapping = rng.sample(range(1, n + 1), 9)
            flips = [rng.getrandbits(1) for _ in mapping]

            def rename(match):
                i = int(match[2]) - 1
                negative = bool(match[1]) ^ flips[i]
                return f"{'~' if negative else ''}x{mapping[i]}"

            rows = (guarded + "+1 x8 +1 x9 >= 1 ;\n").splitlines(keepends=True)
            rng.shuffle(rows)
            path = root / f"renamed_{index}.opb"
            path.write_text(f"* #variable= {n} #constraint= 4\n" +
                            re.sub(r"(~?)x(\d+)", rename, "".join(rows)))
            expected = count_models(path)
            if expected != 96 * 2**(n - 9):
                raise AssertionError("renaming changed the model count")
            for cache in (0, 512):
                for learn in ("-simp-learn", "-no-simp-learn"):
                    for jump in ("-no-bj", "-bjthd=0.99"):
                        label = f"{path.name}/{cache}/{learn}/{jump}"
                        result = run(solver, path, cache, RPR, learn, jump, "-cache-max-age-inserts=1")
                        if count(result, label) != expected:
                            raise AssertionError(f"{label}: expected {expected}")
                        found = stat(result.stdout, "simplification learned", label)
                        if learn == "-no-simp-learn" and found:
                            raise AssertionError(f"{label}: learning disabled")
                        if jump == "-no-bj" and stat(result.stdout, "backjumps", label):
                            raise AssertionError(f"{label}: jump disabled")
                        learned += found
        if not learned:
            raise AssertionError("no renamed formula exercised learning")
        check_guarded(solver, root, args.guarded_cases)
    print("Signed RPR full-pipeline/cache/independent exact-MC checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
