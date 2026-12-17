#!/usr/bin/env python3
"""Check README examples and unified strategy names."""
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
    cases = sorted(Path(__file__).with_name("examples").glob("*.opb"))
    assert len(cases) == 6
    checks = 0
    for case in cases:
        expected = count_models(case)
        for options in ((), ("-heuristic=legacy",), ("-heuristic=td",),
                        ("-heuristic=vcis",), ("-heuristic=dyvcis-p",)):
            result = subprocess.run([str(args.solver.resolve()), "-mode=0", *options, str(case)],
                                    capture_output=True, text=True, timeout=20)
            count = parse_count(result.stdout)
            if result.returncode or count is None or int(count) != expected:
                raise AssertionError(f"{case.name} {options}: expected {expected}\n"
                                     f"{result.stdout}\n{result.stderr}")
            checks += 1
    print(f"README examples and TD/VCIS checks passed: {checks}")


if __name__ == "__main__":
    main()
