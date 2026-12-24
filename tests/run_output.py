#!/usr/bin/env python3
"""Check public output levels, failure parsing, timing and cache summaries."""

import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from pbmc_output import parse_count, parse_stats


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    parser.add_argument("--stats-solver", required=True, type=Path)
    parser.add_argument("--default-heuristic", required=True)
    args = parser.parse_args()
    solver = args.solver.resolve()
    stats_solver = args.stats_solver.resolve()

    def run(case, *options, diagnostics=False):
        result = subprocess.run([str(stats_solver if diagnostics else solver), *options, str(case)],
                                capture_output=True, text=True, timeout=20)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        if not diagnostics:
            assert result.stderr and all(line.startswith("[INFO] ")
                                         for line in result.stderr.splitlines()), result.stderr
            assert "[INFO] Solver: PBCSim" in result.stderr
            lines = result.stdout.splitlines()
            assert lines[0] == lines[-1] == "*" * 37, result.stdout
            assert "[INFO]" not in result.stdout
            for parameter in ("Branch heuristic:", "Input size:", "Counting mode:",
                              "Tree decomposition:", "Simplification:", "Cache admission"):
                assert parameter not in result.stdout, result.stdout
            for detail in ("Counting mode:", "seed=", "fallback=", "candidate pool=",
                           "score policy=", "TD=", "VCIS=", "coefficient phase=",
                           "LP backend:", "Tree decomposition:",
                           "Cache: enabled", "Cache: disabled", "key order="):
                assert detail not in result.stderr, result.stderr
            assert parse_count(result.stdout) == parse_count(result.stderr + result.stdout)
            stats = parse_stats(result.stdout)
            decompositions = int(stats["Decompose count"])
            selections = int(stats["decisions"])
            total = int(stats["Total actions"])
            assert total == decompositions + selections, result.stdout
            expected = [f"Decompose count: {decompositions}",
                        f"Select_variable count: {selections}",
                        f"Total actions: {total}"]
            start = lines.index(expected[0])
            assert lines[start:start + 3] == expected, result.stdout
        output = result.stderr + result.stdout
        assert "CPU time" not in output, output
        assert "Total dpll actions" not in output, output
        assert "Cache key order" not in output, output
        assert "Cache key profiling" not in output, output
        assert "Cache key builds" not in output, output
        assert "Cache key time" not in output, output
        return output

    for filename, expected in (("two-components.opb", "9"), ("unsat.opb", "0")):
        case = ROOT / "tests/examples" / filename
        output = run(case)
        assert parse_count(output) == expected, output
        assert not re.search(r"^(?:c |s )", output, re.M), output
        assert "Root input" not in output and "log10-estimate" not in output
        assert len(output.splitlines()) <= 25, output
        stats = parse_stats(output)
        assert stats["Branch heuristic"] == args.default_heuristic
        assert "[INFO] Cache admission max cells (N*M) = 512" in output
        assert float(stats["Peak RSS (MB)"]) > 0
        assert float(stats["Real time"]) >= 0
        assert stats["Decompose count"] == ("1" if filename == "two-components.opb" else "0")
        assert stats["decisions"] == ("2" if filename == "two-components.opb" else "0")
        assert "Select_variable count:" in output

        detailed = run(case, diagnostics=True)
        assert f"c s exact arb int {expected}" in detailed
        assert "c o [Root input]" in detailed
        assert "c o SAT starts" not in detailed

    for filename in ("two-components.opb", "unsat.opb"):
        output = run(ROOT / "tests/examples" / filename, "-cache-max-cells=0")
        stats = parse_stats(output)
        assert "[INFO] Cache admission max cells (N*M) = 0" in output, output
        assert stats["Cache lookup"] == stats["Cache hit"] == "0", output

    case = ROOT / "tests/examples/two-components.opb"
    for flag in ("-help",):
        help_result = subprocess.run([str(solver), flag], capture_output=True, text=True, timeout=5)
        help_text = help_result.stdout + help_result.stderr
        assert help_result.returncode == 0 and len(help_text) < 50000, len(help_text)
        for removed in ("-varscore", "-mode", "-cache-key-single-sort", "-cache-key-profile"):
            assert removed not in help_text, (flag, removed)
        assert not re.search(r"^\s+-verb\b", help_text, re.M), help_text
        assert "--help" not in help_text, help_text
        assert "Branch heuristic: legacy, td, vcis" in help_text, help_text
        assert "Score selection rule:" in help_text, help_text
        assert f"(default: {args.default_heuristic})" in help_text, help_text
        for parameter in ("-heuristic", "-heuristic-seed", "-tdtime", "-vs", "-bj", "-bjthd"):
            assert parameter in help_text, (flag, parameter)
    for cache in (0, 20):
        output = run(case, f"-cache-max-cells={cache}")
        assert parse_count(output) == "9", output
        assert not re.search(r"^(?:c |s )", output, re.M)
        assert len(output.splitlines()) <= 25, output
        stats = parse_stats(output)
        lookups, hits = int(stats["Cache lookup"]), int(stats["Cache hit"])
        assert lookups == hits + int(stats["Cache misses"])
        assert float(stats["simplification time"]) <= float(stats["Real time"]) + 0.000001
        ratio = stats["Simplification time ratio"]
        assert ratio.endswith("%") and 0 <= float(ratio[:-1]) <= 100
        if cache == 0:
            assert lookups == 0 and stats["Cache hit ratio"] == "N/A"
            assert stats["Peak number of cache entries"] == "0"
        else:
            assert int(stats["Peak number of cache entries"]) > 0

    fixed_brs = "-ablation=1:2:3:4:5:6:7:8:9:10"
    summary = parse_stats(run(case, "-heuristic=legacy", fixed_brs, "-cache-max-age-inserts=31"))
    assert summary["Branch heuristic"] == "legacy" and summary["Simplification"] == "fixed BRS"
    assert "SB-LP" in summary["Disabled simplifications"] and "RIR-LP" in summary["Disabled simplifications"]
    assert parse_stats(run(case))["Disabled simplifications"] == "none (all enabled)"
    assert "[INFO] Cache max insertion age = 31" in run(case, "-cache-max-age-inserts=31")
    assert parse_stats(run(case, "-ablation=1:2:3:4:5:6:7:8:9"))["Simplification"] == "fixed BRS, RIR-LP"
    assert parse_stats(run(case, "-heuristic=legacy", diagnostics=True))["Tree decomposition"] == "off"
    assert parse_stats(run(case, "-heuristic=vcis", diagnostics=True))["Tree decomposition"].startswith("skipped")

    with tempfile.TemporaryDirectory(prefix="pbmc-output-") as directory:
        # Free variables contribute factors of two. They do not produce a
        # decomposition event. More than two connected components count once.
        for groups, decompositions in ((1, 0), (3, 1)):
            instance = Path(directory) / f"components-{groups}.opb"
            instance.write_text(f"* #variable= {groups * 2 + 1} #constraint= {groups}\n" + "".join(
                f"+1 x{2 * i + 1} +1 x{2 * i + 2} >= 1 ;\n" for i in range(groups)))
            for diagnostics in (False, True):
                report = run(instance, fixed_brs, diagnostics=diagnostics)
                assert parse_count(report) == str(2 * 3 ** groups)
                assert parse_stats(report)["Decompose count"] == str(decompositions)
                assert parse_stats(report)["decisions"] == str(groups)
                if diagnostics:
                    assert re.search(r"^c o Select_variable count\s+=", report, re.M)

        cycle = Path(directory) / "cycle.opb"
        cycle.write_text("* #variable= 26 #constraint= 26\n" + "".join(
            f"+1 x{i + 1} +1 x{(i + 1) % 26 + 1} >= 1 ;\n" for i in range(26)))
        # Exercise the actual TD helpers, not just the small-input skip path.
        # Exercise TD/output with broad cache admission; the old N*M=20
        # policy is checked separately and makes this search much larger.
        output = run(cycle, "-heuristic=vcis", "-tdtime=0.05", "-cache-max-cells=1000000", diagnostics=True)
        assert parse_stats(output)["Tree decomposition"] == "used", output
        fib = [0, 1]
        for _ in range(26):
            fib.append(fib[-1] + fib[-2])
        assert int(parse_count(output)) == fib[25] + fib[27]
        td_output = run(cycle, "-heuristic=td", "-tdtime=0.05", "-cache-max-cells=1000000", diagnostics=True)
        assert parse_stats(td_output)["Tree decomposition"] == "used", td_output
        assert parse_count(td_output) == parse_count(output)
    for name, options, expected in (
        ("vcis", ("-heuristic=vcis",), "off"), ("td", ("-heuristic=td",), "off"),
        ("dyvcis-p", ("-heuristic=dyvcis-p",), "on"),
        ("dyvcis-tight", ("-heuristic=dyvcis-tight",), "off"),
    ):
        for filename in ("two-components.opb", "unsat.opb"):
            detailed = run(ROOT / "tests/examples" / filename, *options, diagnostics=True)
            stats = parse_stats(detailed)
            assert stats["Branch heuristic"] == name
            assert stats["Heuristic pool"] == expected
            assert "Tree decomposition" in stats and "Coefficient phase" in stats

    huge = "9" * 1000
    assert parse_count(f"Status: SATISFIABLE\nCounting mode: mc\nNumber of solutions: {huge}\n") == huge
    assert parse_count(f"c s exact arb int {huge}\n") == huge
    assert parse_count("Status: UNKNOWN\nNumber of solutions: 0\n") is None
    assert parse_count("Status: ERROR\nNumber of solutions: 0\n") is None
    assert parse_count("c s exact arb int 0\ns UNKNOWN\n") is None
    assert parse_count("Status: UNKNOWN\n") is None
    assert parse_count("[INFO] Counting mode: wmc\nNumber of solutions: 9\n") is None
    assert parse_stats("[INFO] Tree decomposition: off\n")["Tree decomposition"] == "off"
    for option in ("-mode=0", "-verb=-1", "-verb=0", "-verb=1", "-verb=2", "-verb=3",
                   "--help", "--help-verb", "-help-verb", "--heuristic=dhp-p",
                   "-cache-key-single-sort", "-no-cache-key-single-sort",
                   "-cache-key-profile", "-no-cache-key-profile"):
        rejected = subprocess.run([str(solver), option, str(case)], capture_output=True, text=True)
        assert rejected.returncode != 0
    print("PBCSim summary, regression diagnostics, cache defaults and parser checks passed.")


if __name__ == "__main__":
    main()
