#!/usr/bin/env python3
"""Check README examples, the original TD/VCIS combinations and their guard."""
import argparse
from pathlib import Path
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).parent / "inprocessing"))
from mc_oracle import count_models
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from pbmc_output import parse_count


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    args = parser.parse_args()
    cases = sorted((Path(__file__).resolve().parents[1] / "examples/opb").glob("*.opb"))
    assert len(cases) == 6
    checks = 0
    for case in cases:
        expected = count_models(case)
        for options in ((), ("-no-td",), ("-no-td", "-vcis=off"),
                        ("-td", "-vcis=off"), ("-td", "-vcis=on")):
            result = subprocess.run([str(args.solver.resolve()), "-mode=0", *options, str(case)],
                                    capture_output=True, text=True, timeout=20)
            count = parse_count(result.stdout)
            if result.returncode or count is None or int(count) != expected:
                raise AssertionError(f"{case.name} {options}: expected {expected}\n"
                                     f"{result.stdout}\n{result.stderr}")
            checks += 1
    result = subprocess.run([str(args.solver.resolve()), "-vcis=invalid", str(cases[0])],
                            capture_output=True, text=True, timeout=20)
    assert result.returncode != 0 and "-vcis must be" in result.stderr
    result = subprocess.run([str(args.solver.resolve()), "-no-td", "-vcis=on", str(cases[0])],
                            capture_output=True, text=True, timeout=20)
    assert result.returncode != 0 and "requires -td" in result.stderr
    print(f"README examples and TD/VCIS checks passed: {checks}")


if __name__ == "__main__":
    main()
