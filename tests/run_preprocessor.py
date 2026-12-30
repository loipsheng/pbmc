#!/usr/bin/env python3
"""Check the external one-pass OPB contract independently of the search engine."""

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
        "comment": "* #variable= 2 #constraint= 1\n* # known_count 99\nx1 x2 >= 1 ;\n",
        "conflict": "* #variable= 2 #constraint= 2\nx1 >= 1 ;\n~x1 >= 1 ;\n",
        "probe_conflict": ("* #variable= 2 #constraint= 4\nx1 x2 >= 1 ;\nx1 ~x2 >= 1 ;\n"
                           "~x1 x2 >= 1 ;\n~x1 ~x2 >= 1 ;\n"),
        "fixed": "* #variable= 7 #constraint= 3\nx2 x4 >= 1 ;\n~x2 x4 >= 1 ;\nx4 ~x6 x7 = 2 ;\n",
        "side": "* #variable= 3 #constraint= 2\nx1 x2 x3 >= 1 ;\nx1 x2 x3 = 1 ;\n",
        "signed": "* #variable= 4 #constraint= 2\n-2 ~x1 +2 x2 <= 0 ;\nx4 = 0 ;\n",
        "sb": backbone_formula(True, False, 0),
        "sc": joint_formula((False,) * 4),
    }
    for name, content in cases.items():
        (source / (name + ".opb")).write_text(content)
    rng = random.Random(20261230)
    for i in range(120):
        (source / "sub" / f"{i}.opb").write_text(formula(rng, i))

    summary = run(sim, "-output", output, source)
    assert "failed 0" in summary.stderr and not summary.stdout
    assert not (output / "ignored.txt").exists()
    assert (output / "order.opb").read_bytes() == unchanged
    assert (output / "zero.opb").read_text() == "# known_count 1\n"
    assert (output / "chain.opb").read_text() == "# known_count 2\n"
    assert (output / "single_probe.opb").read_text() == "# known_count 4\n"
    assert (output / "binary.opb").read_text() == "# known_count 1\n"
    assert count_models(output / "large.opb") == 12
    # An explicit second pass can normalize the row strengthened by SC-LP.
    first, second = output / "one_pass.opb", root / "second.opb"
    run(sim, first, "-output", second)
    assert parse_opb(first)[1][0].rhs == 4 and parse_opb(second)[1][0].rhs == 2
    assert set(satisfying_assignments(first)) == set(satisfying_assignments(second))
    for name in ("conflict", "probe_conflict"):
        assert (output / (name + ".opb")).read_text() == "# known_count 0\n"
    assert (output / "sb.opb").read_text() == "# known_count 4\n"
    n, rows = parse_opb(output / "fixed.opb")
    assert n == 6 and len(rows) == 1 and rows[0].comparator == "="
    assert {(t.variable, t.negated) for t in rows[0].terms} == {(5, True), (6, False)}
    _, rows = parse_opb(output / "side.opb")
    assert len(rows) == 2 and all(row.comparator == ">=" for row in rows)
    _, rows = parse_opb(output / "sc.opb")
    assert len(rows) == 1 and rows[0].rhs == 3 and all(t.coefficient == 1 for t in rows[0].terms)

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
