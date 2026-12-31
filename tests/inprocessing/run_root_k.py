#!/usr/bin/env python3
"""Check the root threshold against an all-pair oracle and verify model counts."""

import argparse
import math
import random
import re
import subprocess
import sys
import tempfile
from fractions import Fraction
from itertools import combinations
from pathlib import Path

sys.dont_write_bytecode = True

from mc_oracle import count_models, parse_opb
from run_gate_4b import count, stat
from run_rpr_opposite import OFF


def expected(path):
    _, rows = parse_opb(path)
    supports = []
    for row in rows:
        net = {}
        for term in row.terms:
            net[term.variable] = net.get(term.variable, 0) + (
                -term.coefficient if term.negated else term.coefficient)
        supports.append({v for v, coefficient in net.items() if coefficient})
    n = len(set().union(*supports))
    pairs = len(rows) * (len(rows) - 1) // 2
    intersection = union = 0
    for a, b in combinations(supports, 2):
        intersection += len(a & b)
        union += len(a | b)
    shrink = Fraction(pairs, pairs + 1)
    pooled = Fraction(intersection, union) if union else Fraction(0)
    score = shrink * pooled
    raw = n * (1 - score)
    k = (2 * raw.numerator + raw.denominator) // (2 * raw.denominator)
    return {"Root K state": "complete", "Root K policy": "SC/SC-LP + SB-LP",
            "Root K formula": "pooled-shrink", "Root K n0": str(n),
            "Root K m0": str(len(rows)), "Root K s0": str(sum(map(len, supports))),
            "Root K W": str(intersection), "Root K D": str(union),
            "Root K all pairs": str(pairs), "Root K shrink": str(shrink),
            "Root K Jpool": str(pooled), "Root K Jreg": str(score),
            "Root K value": str(min(n, max(1, k)) if n else 0)}


def check(solver, path, large=False):
    features = expected(path)
    models = count_models(path)
    options = [(0, OFF, False)]
    for cache in (0, 20):
        options.append((cache, "1:2:3:4:7:8:9:10" if large else "", True))
        options.append((cache, "1:2:3:4:6:7:8:9:10", False))
        options.append((cache, "1:2:3:4:5:7:8:9:10", False))
    for cache, ablation, uses_k in options:
        label = f"{path.name}/cache={cache}/ablation={ablation}"
        result = subprocess.run([str(solver), "-heuristic=legacy", "-vs=0",
                                 f"-cache-max-cells={cache}", f"-ablation={ablation}", str(path)],
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                check=False, timeout=30)
        if count(result, label) != models:
            raise AssertionError(f"{label}: K scheduling changed the exact model count")
        stats = dict(re.findall(r"^c o (Root K.*?)\s+=\s+(.*?)\s*$", result.stdout, re.MULTILINE))
        if not uses_k:
            if stats:
                raise AssertionError(f"{label}: computed K without any adaptive rule")
            continue
        for name, value in features.items():
            if stats.get(name) != value:
                raise AssertionError(f"{label}: {name}={stats.get(name)}, expected {value}")
        if result.stdout.count("c o [Root K diagnostics]") != 1:
            raise AssertionError(f"{label}: expected one root K diagnostic")
        seconds = float(stats["Root K seconds"])
        if not math.isfinite(seconds) or seconds < 0:
            raise AssertionError("invalid root K time")


def check_routing(solver, path):
    cases = (
        # n_t=2, K=3 after native propagation fixes x3 and x4.
        ("below", 4, 3, ["+1 x1 +1 x2 +1 x3 +1 x4 >= 3",
                         "+1 x3 >= 1", "+1 x4 >= 1"], (True, False)),
        # n_t=K=2 after native propagation fixes x3.
        ("at", 3, 2, ["+1 x1 +1 x2 +1 x3 >= 2",
                      "+1 x1 +1 x2 -1 x3 >= 0", "+1 x3 >= 1"], (True, False)),
        # n_t=3, K=2 before branching. One branch assignment fixes the rest.
        ("above", 3, 2, ["+2 x1 -1 x2 -1 x3 >= 0",
                         "-2 x1 +1 x2 +1 x3 >= 0"], (False, True)),
        # SC-LP at the root and SC in the smaller components after branching.
        ("cross", 3, 2, ["+1 x1 +1 x2 +1 x3 >= 1",
                         "-1 x1 -1 x2 -1 x3 >= -2"], (True, True)),
        # x2 stays in the root variable list after fixing x1, but only one row remains.
        ("free in component", 4, 2, ["+1 x1 +1 x2 +1 x3 +1 x4 >= 1"] * 3 +
         ["+1 x3 +1 x4 >= 1", "+1 x1 >= 1"], (False, False)),
    )
    for name, n, k, rows, expected_calls in cases:
        path.write_text(f"* #variable= {n} #constraint= {len(rows)}\n" +
                        "".join(f"{row} ;\n" for row in rows))
        models = count_models(path)
        sclp_only = (False, name not in ("below", "free in component"))
        profiles = [
            ("1:2:3:4:7:8:9:10", expected_calls, (False, False), True),
            ("1:2:3:4:6:7:8:9:10", (True, False), (False, False), False),
            ("1:2:3:4:5:7:8:9:10", sclp_only, (False, False), False),
            (OFF, (False, False), (False, False), False),
        ]
        if name in ("below", "at", "above"):
            allow_lp = name == "above"
            # At N=Kv two inequalities remain. Only the "below" case
            # has fewer than two rows. RIR-LP no longer consults Kv.
            allow_rir = name != "below"
            profiles.extend((
                ("1:3:4:7:8:9", expected_calls, (allow_lp, allow_rir), True),
                ("1:2:3:4:7:8:9", expected_calls, (False, allow_rir), True),
                ("1:3:4:7:8:9:10", expected_calls, (allow_lp, False), True),
                ("1:3:4:6:7:8:9", (True, False), (allow_lp, allow_rir), True),
                ("1:3:4:5:7:8:9", sclp_only, (allow_lp, allow_rir), True),
                ("1:3:4:5:6:7:8:9", (False, False), (allow_lp, allow_rir), True),
                ("1:2:3:4:5:6:7:8:9", (False, False), (False, allow_rir), False),
            ))
        for ablation, calls, lp_calls, uses_k in profiles:
            label = f"{name}/ablation={ablation}"
            result = subprocess.run(
                [str(solver), "-heuristic=legacy", "-vs=0", "-cache-max-cells=0",
                 f"-ablation={ablation}", str(path)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, check=False, timeout=30,
            )
            if count(result, label) != models:
                raise AssertionError(f"{label}: expected exact count {models}")
            actual = tuple(stat(result.stdout, rule + " calls", label) > 0
                           for rule in ("SC", "SC-LP"))
            if actual != calls:
                raise AssertionError(f"{label}: SC/SC-LP called={actual}, expected {calls}")
            if uses_k:
                if stat(result.stdout, "Root K value", label) != k:
                    raise AssertionError(f"{label}: expected K={k}")
            elif "c o [Root K diagnostics]" in result.stdout:
                raise AssertionError(f"{label}: computed root K without any adaptive rule")
            actual_lp = tuple(stat(result.stdout, rule + " calls", label) > 0
                              for rule in ("SB-LP", "RIR-LP"))
            if actual_lp != lp_calls:
                raise AssertionError(f"{label}: SB-LP/RIR-LP called={actual_lp}, expected {lp_calls}")


def check_constraint_gate(solver, path):
    # x4 is unmentioned and x5 cancels. All net widths and Kc are 3. All rows disappear on either root decision once
    # propagated, so the above-limit case cannot call RIR in a child.
    for m in (2, 3, 4):
        path.write_text(f"* #variable= 5 #constraint= {m}\n" +
                        "2 x1 -1 x2 -1 x3 +1 x5 -1 x5 >= 0 ;\n" * (m-1) +
                        "-2 x1 +1 x2 +1 x3 >= 0 ;\n")
        for rup in (False, True):
            disabled = "1:2:3:4:5:6:7:8" + ("" if rup else ":9")
            result = subprocess.run([str(solver), "-heuristic=legacy", "-vs=0",
                                     f"-ablation={disabled}", str(path)], text=True,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
            label = f"M={m}, RUP={rup}"
            assert count(result, label) == count_models(path)
            assert stat(result.stdout, "RIR-LP Kc", label) == 3
            assert "Root K state" not in result.stdout
            # With RUP disabled all duplicate directions stay in the model.
            # With RUP enabled it reduces the four-row case below the cap.
            assert (stat(result.stdout, "RIR-LP calls", label) > 0) == (rup or m <= 3), label


def check_gate_after_bicp(solver, path):
    # At the root n_t=3 and K=2. BICP fixes x1 and leaves x2 + x3 >= 1.
    path.write_text("* #variable= 3 #constraint= 4\n"
                    "+1 x1 +1 x3 >= 1 ;\n+1 x1 +1 x2 >= 1 ;\n"
                    "+1 x1 +1 ~x2 >= 1 ;\n+1 x2 +1 x3 >= 1 ;\n")
    models = count_models(path)
    for ablation, rule, sb_calls in (("3:4:5:6:7:8:9", "BICP", 0),
                                     ("1:3:4:5:6:7:8:9", "SB-LP", 1)):
        label = f"gate after BICP/ablation={ablation}"
        result = subprocess.run(
            [str(solver), "-heuristic=legacy", "-vs=0", "-cache-max-cells=0",
             f"-ablation={ablation}", str(path)], text=True, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, check=False, timeout=30,
        )
        if count(result, label) != models or stat(result.stdout, "Root K value", label) != 2:
            raise AssertionError(f"{label}: unexpected count or root threshold")
        if stat(result.stdout, rule + " implied", label) != 1:
            raise AssertionError(f"{label}: {rule} should fix x1")
        if stat(result.stdout, "SB-LP calls", label) != sb_calls:
            raise AssertionError(f"{label}: did not use the variable count after BICP")


def check_lp_row_gate(solver, path):
    # The original support overlap gives K=2 in both cases. The tautological
    # second row disappears before the first LP stage, while n_t stays at 4.
    for second_row, expect_lp in ((">= 0", False), ("<= 2", True)):
        path.write_text("* #variable= 4 #constraint= 2\n"
                        "+1 x1 +1 x2 +1 x3 +1 x4 >= 2 ;\n"
                        f"+1 x1 +1 x2 +1 x3 +1 x4 {second_row} ;\n")
        models = count_models(path)
        for ablation in ("", "5"):
            label = f"LP row gate/{second_row}/ablation={ablation}"
            result = subprocess.run(
                [str(solver), "-heuristic=legacy", "-cache-max-cells=0",
                 f"-ablation={ablation}", str(path)], text=True, stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT, check=False, timeout=30,
            )
            if count(result, label) != models or stat(result.stdout, "Root K value", label) != 2:
                raise AssertionError(f"{label}: unexpected count or root threshold")
            for rule in ("SB-LP", "SC-LP", "RIR-LP"):
                # Unit coefficients enter SC-LP but need no optimization.
                for metric, expected in (("calls", expect_lp),
                                         ("LP calls", expect_lp and rule != "SC-LP")):
                    if (stat(result.stdout, f"{rule} {metric}", label) > 0) != expected:
                        raise AssertionError(f"{label}: unexpected {rule} {metric}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    cases = Path(__file__).resolve().parent / "cases"
    for name in ("cs_reason.opb", "signed_equality.opb", "rpr_opposite_guarded.opb"):
        check(solver, cases / name)
    formulas = [
        "* #variable= 4 #constraint= 3\n+1 x1 +1 x2 >= 1 ;\n"
        "+1 x2 +1 x3 >= 1 ;\n+1 x2 +1 x4 >= 1 ;\n",
        "* #variable= 8 #constraint= 99\n0 x8 >= 0 ;\n"
        "+2 x1 +3 ~x1 +1 x2 = 2 ;\n+3 x2 -1 x2 +1 x1 <= 3 ;\n"
        "+1 x3 +1 ~x3 >= 1 ;\n>= 0 ;\n= 0 ;\n",
        "* #variable= 3 #constraint= 2\n+1 x1 +1 x2 +1 x3 >= 1 ;\n"
        "+1 ~x1 +1 ~x2 +1 ~x3 >= 1 ;\n",
        "* #variable= 4 #constraint= 2\n+1 x1 +1 x2 >= 1 ;\n+1 x3 +1 x4 >= 1 ;\n",
        "* #variable= 0 #constraint= 0\n",
        "* #variable= 4 #constraint= 0\n",
        "* #variable= 3 #constraint= 1\n0 x1 >= 1 ;\n",
    ]
    rng = random.Random(120217)
    for _ in range(10):
        rows = []
        for _ in range(rng.randint(1, 6)):
            terms = [f"{rng.randint(-3, 4):+d} {rng.choice(('', '~'))}x{rng.randint(1, 5)}"
                     for _ in range(rng.randint(1, 7))]
            rows.append(" ".join(terms) + f" {rng.choice(('>=', '<=', '='))} {rng.randint(-3, 7)} ;\n")
        formulas.append(f"* #variable= 5 #constraint= {len(rows)}\n" + "".join(rows))
    with tempfile.TemporaryDirectory(prefix="pbmc-root-k-") as directory:
        path = Path(directory) / "input.opb"
        for formula in formulas:
            path.write_text(formula)
            check(solver, path)
        path.write_text("* #variable= 2 #constraint= 700\n" + "+1 x1 +1 x2 >= 1 ;\n" * 700)
        check(solver, path, large=True)
        check_routing(solver, path)
        check_constraint_gate(solver, path)
        check_gate_after_bicp(solver, path)
        check_lp_row_gate(solver, path)
    print("Independent pooled root K, exact-MC oracles, and adaptive routing passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
