#!/usr/bin/env python3
"""Check the external one-pass OPB contract independently of the search engine."""

from itertools import combinations
import random
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent / "inprocessing"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from mc_oracle import count_models, parse_opb, satisfying_assignments
from pbmc_output import parse_count
from run_gate_5_lp1 import backbone_formula
from run_gate_5_lp2 import joint_formula
from run_simplify_design import formula


def run(*args, success=True):
    result = subprocess.run(args, capture_output=True, text=True, timeout=20)
    assert (result.returncode == 0) == success, (args, result.stdout, result.stderr)
    return result


def main(sim, solver, stats_solver, root):
    source, output = root / "input", root / "out"
    (source / "sub").mkdir(parents=True)
    unchanged = (b"* #variable= 5 #constraint= 2\r\n* keep order and whitespace\r\n"
                 b" x5   x4 <= 1 ;\r\nx3 x2 x1 = 1 ;")
    (source / "order.opb").write_bytes(unchanged)
    (source / "ignored.txt").write_text("not an instance")
    cases = {
        "zero": "* #variable= 0 #constraint= 0\n",
        "chain": "* #variable= 4 #constraint= 3\nx1 >= 1 ;\n~x1 x2 >= 1 ;\n~x2 x3 >= 1 ;\n",
        "single_probe": "* #variable= 3 #constraint= 2\nx1 x2 >= 1 ;\nx1 ~x2 >= 1 ;\n",
        "probe_fixpoint": ("* #variable= 4 #constraint= 4\n"
                           "x1 x2 >= 1 ;\n~x1 x2 >= 1 ;\n"
                           "~x2 x3 x4 >= 1 ;\n~x2 ~x3 x4 >= 1 ;\n"),
        "binary": "* #variable= 2 #constraint= 1\n2 x1 x2 = 1 ;\n",
        # x5 is fixed after the weighted row has been attached. Its residual
        # is x4 OR x6, so neither variable can be fixed by SB-LP.
        "large": ("* #variable= 6 #constraint= 6\n"
                  + backbone_formula(False, False, 0).split("\n", 1)[1]
                  + "3000000000 x4 +2999999999 x5 +1 x6 >= 3000000000 ;\nx5 >= 1 ;\n"),
        "one_pass": ("* #variable= 4 #constraint= 3\n"
                     "+4 x1 +6 ~x2 +4 x3 +3 ~x4 +3 ~x1 >= 7 ;\n"
                     "+5 x3 +5 x2 +1 x4 +4 ~x3 >= 9 ;\n"
                     "+5 ~x1 +5 x4 +3 x1 <= 8 ;\n"),
        "no_early_card": ("* #variable= 7 #constraint= 5\n"
                          "+7 x1 +5 ~x2 +7 x3 +6 x4 +6 x5 +4 x6 +1 ~x7 +1 x1 <= 15 ;\n"
                          "+2 x7 +2 x5 +6 ~x4 +1 x6 +3 x7 >= 1 ;\n"
                          "+2 ~x4 +6 x3 +3 x7 +2 x1 +2 ~x6 +4 x4 <= 6 ;\n"
                          "+1 x3 +6 x6 +1 x1 +2 x4 +2 x2 +6 x7 +2 x5 +2 ~x3 <= 9 ;\n"
                          "+1 x3 +1 ~x6 +1 x3 = 1 ;\n"),
        "comment": "* #variable= 2 #constraint= 1\n* # known_count 99\nx1 x2 >= 1 ;\n",
        "conflict": "* #variable= 2 #constraint= 2\nx1 >= 1 ;\n~x1 >= 1 ;\n",
        "probe_conflict": ("* #variable= 2 #constraint= 4\nx1 x2 >= 1 ;\nx1 ~x2 >= 1 ;\n"
                           "~x1 x2 >= 1 ;\n~x1 ~x2 >= 1 ;\n"),
        "fixed": "* #variable= 7 #constraint= 3\nx2 x4 >= 1 ;\n~x2 x4 >= 1 ;\nx4 ~x6 x7 = 2 ;\n",
        "side": "* #variable= 3 #constraint= 2\nx1 x2 x3 >= 1 ;\nx1 x2 x3 = 1 ;\n",
        "signed": "* #variable= 4 #constraint= 2\n-2 ~x1 +2 x2 <= 0 ;\nx4 = 0 ;\n",
        "sb": backbone_formula(True, False, 0),
        # Keep opposite polarities distinct. Only the longer clause containing ~x1 is subsumed.
        "signed_subset": ("* #variable= 5 #constraint= 3\n"
                          "~x1 x2 x3 >= 1 ;\nx1 x2 x4 >= 1 ;\n~x1 x2 >= 1 ;\n"),
        # 210 clauses span multiple bitset words. The 84 minimal clauses all
        # have Boolean counterexamples under the global cardinality bound.
        "clause_union": ("* #variable= 9 #constraint= 211\n"
                         + "".join(" ".join(f"x{i}" for i in group) + " >= 1 ;\n"
                                   for size in (4, 3) for group in combinations(range(1, 10), size))
                         + "x1 x2 x3 x4 x5 x6 x7 x8 x9 <= 7 ;\n"),
        # Forcing x1=x2=0 forces x3 through x6 true, which violates the cap.
        # Without a witness we must still run the usual redundancy proof.
        "cap_proof": ("* #variable= 6 #constraint= 6\n"
                      "x1 x2 >= 1 ;\nx1 x3 >= 1 ;\nx1 x4 >= 1 ;\nx2 x5 >= 1 ;\n"
                      "x2 x6 >= 1 ;\nx1 x2 x3 x4 x5 x6 <= 3 ;\n"),
        # Three disjoint K4s require nine Boolean ones, but the all-half LP
        # assignment meets the bound. A fractional witness is LP-only.
        "half_cover": ("* #variable= 12 #constraint= 19\n"
                       + "".join(f"x{i} x{j} >= 1 ;\n" for start in (1, 5, 9)
                                 for i, j in combinations(range(start, start + 4), 2))
                       + "x1 x2 x3 x4 x5 x6 x7 x8 x9 x10 x11 x12 <= 7 ;\n"),
        # The five four-variable rows imply 4 * sum(x) >= 10.
        "lp_infeasible": ("* #variable= 5 #constraint= 6\n"
                          + "".join(" ".join(f"x{i}" for i in group) + " >= 2 ;\n"
                                    for group in combinations(range(1, 6), 4))
                          + "x1 x2 x3 x4 x5 <= 2 ;\n"),
        # A triangle and a disjoint edge imply sum(x) >= 5/2. With
        # M=5 > Kc=2 the only eligible target is the final width-5 row.
        "lp_at_width": ("* #variable= 5 #constraint= 5\n"
                        "x1 x2 >= 1 ;\nx1 x3 >= 1 ;\nx2 x3 >= 1 ;\nx4 x5 >= 1 ;\n"
                        "x1 x2 x3 x4 x5 >= 3 ;\n"),
        # With M above both Kc and every target width, retain the row.
        "lp_redundant": ("* #variable= 5 #constraint= 11\n"
                         + "".join(f"x{i} x{j} >= 1 ;\n" for i, j in combinations(range(1, 6), 2))
                         + "x1 x2 x3 x4 x5 >= 3 ;\n"),
        # The same four-variable residual takes SC-LP at N=4 > K=3 and
        # SC at N=K=4 after native propagation fixes the added variable.
        "above_k": joint_formula((False,) * 4),
        "at_k": (joint_formula((False,) * 4, free=1).replace("#constraint= 4", "#constraint= 5")
                 + "x5 >= 1 ;\n"),
    }
    # Each complementary pair implies 2*literal >= 1, tight at x_i = 1/2.
    for literal in ("x1", "~x1"):
        cases["half_" + literal] = "* #variable= 5 #constraint= 8\n" + "".join(
            literal + " " + " ".join(f"{sign}x{i}" for i in group) + " >= 2 ;\n"
            for group in combinations(range(2, 6), 3) for sign in ("", "~"))
    for name, content in cases.items():
        (source / (name + ".opb")).write_text(content)
    rng = random.Random(20261230)
    for i in range(120):
        (source / "sub" / f"{i}.opb").write_text(formula(rng, i))

    summary = run(sim, "-output", output, source)
    assert "failed 0" in summary.stderr and not summary.stdout
    run(sim, "--backend", "mip", source, success=False)
    run(sim, "--backend=mip", source, success=False)
    assert not (output / "ignored.txt").exists()
    assert (output / "order.opb").read_bytes() == unchanged
    assert (output / "zero.opb").read_text() == "# known_count 1\n"
    assert (output / "chain.opb").read_text() == "# known_count 2\n"
    assert (output / "single_probe.opb").read_text() == "# known_count 4\n"
    assert (output / "probe_fixpoint.opb").read_text() == "# known_count 4\n"
    assert (output / "binary.opb").read_text() == "# known_count 1\n"
    assert count_models(output / "large.opb") == 12
    # SC-LP enables cardinality conversion within this single pass.
    row = parse_opb(output / "one_pass.opb")[1][0]
    assert row.rhs == 2 and all(t.coefficient == 1 for t in row.terms)
    # Running Cardinality before SC-LP as well would lose these weights.
    row = parse_opb(output / "no_early_card.opb")[1][0]
    assert row.rhs == 11 and sorted(t.coefficient for t in row.terms) == [5, 5, 6, 8]
    for name in ("conflict", "probe_conflict", "lp_infeasible"):
        assert (output / (name + ".opb")).read_text() == "# known_count 0\n"
    # The LP admits x1=1, x2=x3=1/2, so the Boolean backbone stays hidden.
    assert (output / "sb.opb").read_bytes() == (source / "sb.opb").read_bytes()
    for literal in ("x1", "~x1"):
        assert parse_opb(output / f"half_{literal}.opb")[0] == 4
    assert len(parse_opb(output / "lp_at_width.opb")[1]) == 4
    assert (output / "lp_redundant.opb").read_bytes() == (source / "lp_redundant.opb").read_bytes()
    assert len(parse_opb(output / "signed_subset.opb")[1]) == 2
    assert len(parse_opb(output / "clause_union.opb")[1]) == 85
    assert len(parse_opb(output / "cap_proof.opb")[1]) == 5
    assert (output / "half_cover.opb").read_bytes() == (source / "half_cover.opb").read_bytes()
    n, rows = parse_opb(output / "fixed.opb")
    assert n == 6 and len(rows) == 1 and rows[0].comparator == "="
    assert {(t.variable, t.negated) for t in rows[0].terms} == {(5, True), (6, False)}
    _, rows = parse_opb(output / "side.opb")
    assert len(rows) == 2 and all(row.comparator == ">=" for row in rows)
    _, rows = parse_opb(output / "above_k.opb")
    # E-W tests only the width-four row. The three short helpers survive.
    assert len(rows) == 4 and rows[0].rhs == 3 and all(t.coefficient == 1 for t in rows[0].terms)
    assert all(len(r.terms) == 2 for r in rows[1:])
    n, rows = parse_opb(output / "at_k.opb")
    assert n == 4 and len(rows) == 4 and rows[0].rhs == 3
    assert sorted(t.coefficient for t in rows[0].terms) == [1, 1, 1, 2]

    for path in source.rglob("*.opb"):
        dest = output / path.relative_to(source)
        expected = count_models(path)
        text = dest.read_text()
        if text.startswith("#"):
            assert text == f"# known_count {expected}\n", (path, text)
        else:
            n, rows = parse_opb(dest)
            assert f"#constraint= {len(rows)}" in text.splitlines()[0]
            assert count_models(dest) == expected, (path.read_text(), text)
            if n == parse_opb(path)[0]:
                assert set(satisfying_assignments(path)) == set(satisfying_assignments(dest))
        # Both the original and the exported instance go through the same solver.
        assert parse_count(run(solver, path).stdout) == str(expected)
        result = run(solver, dest)
        assert parse_count(result.stdout) == str(expected), result.stdout
        if text.startswith("#"):
            assert f"Number of solutions: {expected} (solved by PBSim)\n" in result.stdout
            status = "SATISFIABLE" if expected else "UNSATISFIABLE"
            assert f"Status: {status}\n" in result.stdout
            assert "Total actions:" not in result.stdout
        else:
            assert "(solved by PBSim)" not in result.stdout
        if text.startswith("#") and path.parent == source:
            report = run(stats_solver, dest).stdout
            assert parse_count(report) == str(expected)
            assert "Solved by PBSim" in report and "Counting starts" not in report
            assert "Root K" not in report and "[Root input]" not in report

    # All clauses share x1, but each pair has private rare literals.
    # The wide sparse index would exceed the dense posting budget.
    sparse = root / "sparse.opb"
    sparse.write_text("* #variable= 258 #constraint= 256\n" + "".join(
        f"x1 ~x{i} x{i+128} {tail}>= 1 ;\n"
        for tail in ("", "x258 ") for i in range(2, 130)))
    sparse_out = root / "sparse_out.opb"
    run(sim, "-output", sparse_out, sparse)
    assert len(parse_opb(sparse_out)[1]) == 128

    big = root / "big.opb"
    big.write_text("* #variable= 150 #constraint= 1\n~x4 = 0 ;\n")
    run(sim, big)
    marker = root / "big.opb.preprocessed"
    assert marker.read_text() == f"# known_count {2**149}\n"
    assert parse_count(run(solver, marker).stdout) == str(2**149)
    run(sim, marker, f"-output={root / 'again'}")
    assert marker.read_bytes() == (root / "again").read_bytes()
    run(sim, big, "-output", big, success=False)
    run(sim, source, "-output", source / "nested", success=False)
    for invalid in ("# known_count -1\n", "# known_count 1\nx1 >= 1 ;\n", "x1 >= 1 ;\n",
                    "# known_count\n1\n", "# known_count 1 extra\n"):
        bad = root / "bad.opb"
        bad.write_text(invalid)
        run(sim, bad, success=False)
        run(solver, bad, success=False)
        assert not (root / "bad.opb.preprocessed").exists()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="pbsim-") as tmp:
        main(*(Path(arg).resolve() for arg in sys.argv[1:]), Path(tmp))
