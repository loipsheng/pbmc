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
    solver = parser.parse_args().solver.resolve()

    def run(case, *options):
        result = subprocess.run([str(solver), *options, str(case)],
                                capture_output=True, text=True, timeout=20)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        level = next((int(option.split("=", 1)[1]) for option in options
                      if option.startswith("-verb=")), 1)
        if level == 1:
            assert result.stderr and all(line.startswith("[INFO] ")
                                         for line in result.stderr.splitlines()), result.stderr
            lines = result.stdout.splitlines()
            assert lines[0] == lines[-1] == "*" * 37, result.stdout
            assert "[INFO]" not in result.stdout
            for parameter in ("Branch heuristic:", "Input size:", "Counting mode:",
                              "Tree decomposition:", "Simplification:", "Cache mode:"):
                assert parameter not in result.stdout, result.stdout
            assert parse_count(result.stdout) == parse_count(result.stderr + result.stdout)
        return result.stderr + result.stdout

    for filename, expected in (("two-components.opb", "9"), ("unsat.opb", "0")):
        case = ROOT / "examples/opb" / filename
        for level in (0, 1, 2):
            output = run(case, f"-verb={level}")
            assert parse_count(output) == expected, output
            if level < 2:
                assert not re.search(r"^(?:c |s )", output, re.M), output
                assert "Root input" not in output and "log10-estimate" not in output
            if level == 0:
                assert len(output.splitlines()) == 3, output
            elif level == 1:
                assert len(output.splitlines()) <= 25, output
                stats = parse_stats(output)
                assert float(stats["Peak RSS (MB)"]) > 0
                assert float(stats["Real time"]) >= 0
                if filename == "unsat.opb":
                    assert stats["Tree decomposition"].startswith("not run")
            else:
                assert f"c s exact arb int {expected}" in output
                assert "c o [Root input]" in output
                assert "c o SAT starts" not in output

    case = ROOT / "examples/opb/two-components.opb"
    for cache in ("legacy", "bypass", "residual"):
        output = run(case, f"-simp-cache={cache}")
        assert parse_count(output) == "9", output
        assert not re.search(r"^(?:c |s )", output, re.M)
        assert len(output.splitlines()) <= 25, output
        stats = parse_stats(output)
        lookups, hits = int(stats["Cache lookup"]), int(stats["Cache hit"])
        assert lookups == hits + int(stats["Cache misses"])
        assert float(stats["simplification time"]) <= float(stats["Real time"]) + 0.000001
        ratio = stats["Simplification time ratio"]
        assert ratio.endswith("%") and 0 <= float(ratio[:-1]) <= 100
        if cache == "bypass":
            assert lookups == 0 and stats["Cache hit ratio"] == "N/A"
            assert stats["Peak number of cache entries"] == "0"
        else:
            assert int(stats["Peak number of cache entries"]) > 0

    assert parse_stats(run(case, "-no-td"))["Tree decomposition"] == "off"
    assert parse_stats(run(case))["Tree decomposition"].startswith("skipped")

    with tempfile.TemporaryDirectory(prefix="pbmc-output-") as directory:
        cycle = Path(directory) / "cycle.opb"
        cycle.write_text("* #variable= 26 #constraint= 26\n" + "".join(
            f"+1 x{i + 1} +1 x{(i + 1) % 26 + 1} >= 1 ;\n" for i in range(26)))
        # Exercise the actual TD helpers, not just the small-input skip path.
        output = run(cycle, "-tdtime=0.05")
        assert parse_stats(output)["Tree decomposition"] == "used", output
        assert not re.search(r"^(?:c |s )", output, re.M), output
        fib = [0, 1]
        for _ in range(26):
            fib.append(fib[-1] + fib[-2])
        assert int(parse_count(output)) == fib[25] + fib[27]
        scores = Path(directory) / "scores.txt"
        scores.write_text("1 100\n")
        output = run(case, f"-varscore={scores}")
        assert parse_count(output) == "9"
        assert parse_stats(output)["Tree decomposition"].startswith("bypassed")

    for mode, label, expected in ((1, "Weighted model count", 3),
                                  (2, "Number of projected solutions", 1),
                                  (3, "Weighted projected model count", 1)):
        output = run(ROOT / "examples/opb/or.opb", f"-mode={mode}", "-verb=0")
        assert f"{label}: {expected}" in output, output
        assert parse_count(output) is None

    huge = "9" * 1000
    assert parse_count(f"Status: SATISFIABLE\nCounting mode: mc\nNumber of solutions: {huge}\n") == huge
    assert parse_count(f"c s exact arb int {huge}\n") == huge
    assert parse_count("Status: UNKNOWN\nNumber of solutions: 0\n") is None
    assert parse_count("Status: ERROR\nNumber of solutions: 0\n") is None
    assert parse_count("c s exact arb int 0\ns UNKNOWN\n") is None
    assert parse_count("Status: UNKNOWN\n") is None
    assert parse_count("[INFO] Counting mode: wmc\nNumber of solutions: 9\n") is None
    assert parse_stats("[INFO] Tree decomposition: off\n")["Tree decomposition"] == "off"
    for option in ("-verb=-1", "-verb=3"):
        rejected = subprocess.run([str(solver), option, str(case)], capture_output=True, text=True)
        assert rejected.returncode != 0
    print("Output levels, real TD, cache summaries, modes and parser checks passed.")


if __name__ == "__main__":
    main()
