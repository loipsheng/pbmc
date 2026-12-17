#!/usr/bin/env python3
"""A single ablation interface controls all recursive simplification rules."""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))

from compare_lp import check_counts, run
from pbmc_output import parse_count, parse_stats
from mc_oracle import count_models
from run_gate_4b import stat
from run_gate_5_lp1 import backbone_formula
from run_gate_5_lp2 import joint_formula
from run_gate_5_lp3 import redundant_formula


def verify(result, expected):
    if result["status"] != "ok" or result["count"] != str(expected):
        raise AssertionError(str(result))
    if "LP scan" in result["stats"]:
        raise AssertionError("obsolete LP profile is still exposed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--solver", required=True, type=Path)
    solver = parser.parse_args().solver.resolve()
    with patch("compare_lp.subprocess.run", side_effect=subprocess.TimeoutExpired(
            "solver", 1, output=b"c s exact arb int 99\n")):
        interrupted = run(solver, Path("not-executed.opb"), "sblp", 1)
        assert interrupted["status"] == "timeout" and "count" not in interrupted
    for code, output in ((1, "c s exact arb int 99\n"), (0, "no count\n")):
        with patch("compare_lp.subprocess.run", return_value=subprocess.CompletedProcess(
                "solver", code, stdout=output)):
            failed = run(solver, Path("not-executed.opb"), "sblp", 1)
            assert failed["status"] == "error" and "count" not in failed
    with tempfile.TemporaryDirectory(prefix="pbmc-ablation-") as directory:
        path = Path(directory) / "input.opb"
        for rule, formula in (("sblp", backbone_formula(False, False, 0)),
                              ("sclp", joint_formula((False,) * 4)),
                              ("rirlp", redundant_formula((False,) * 4))):
            path.write_text(formula)
            expected = count_models(path)
            for cache in (0, 20):
                result = run(solver, path, rule, 30, cache)
                verify(result, expected)
                name = {"sblp": "SB-LP", "sclp": "SC-LP", "rirlp": "RIR-LP"}[rule]
                compiled = result["stats"]["LP backend"] == "GLPK"
                if compiled:
                    assert stat(result["output"], f"{name} MIP calls", rule) > 0
                else:
                    assert stat(result["output"], f"{name} calls", rule) == 0
                off = run(solver, path, "off", 30, cache)
                verify(off, expected)
                assert stat(off["output"], "simplification calls", "all off") > 0
                assert "Root K state" not in off["stats"]
                for label in ("SB-LP", "SC-LP", "RIR-LP"):
                    assert stat(off["output"], f"{label} calls", "off") == 0
                check_counts([result, off])
        path.write_text(backbone_formula(False, False, 0))

        def cli(*flags):
            return subprocess.run([str(solver), "-heuristic=legacy", "-vs=0", *flags, str(path)],
                                  capture_output=True, text=True, timeout=30)

        default = cli()
        assert default.returncode == 0 and parse_count(default.stdout) == str(count_models(path))
        assert parse_stats(default.stdout)["Cache enabled"] == "yes"
        assert stat(default.stdout, "Cache max cells", "default") == 512
        assert stat(default.stdout, "BICP calls", "default") > 0
        lp_off = cli("-ablation=2:6:10")
        assert lp_off.returncode == 0 and parse_count(lp_off.stdout) == parse_count(default.stdout)
        for label in ("SB-LP", "SC-LP", "RIR-LP"):
            assert stat(lp_off.stdout, f"{label} calls", "LP off") == 0
        off_default = cli("-ablation=1:2:3:4:5:6:7:8:9:10")
        assert off_default.returncode == 0 and parse_stats(off_default.stdout)["Cache enabled"] == "yes"
        for flag in ("-inprocess", "-no-inprocess", "-lp-full", "-no-lp-full",
                     "-cs=1", "-simp-cache=residual", "-simp-cache=legacy", "-simp-cache=bypass"):
            rejected = cli(flag)
            assert rejected.returncode != 0 and "Unknown flag" in rejected.stdout + rejected.stderr
        for flags in (("-mode=1", "-ablation=1"), ("-ddnnf", "-ablation=1")):
            rejected = cli(*flags)
            assert rejected.returncode != 0 and ("only supports exact MC" in rejected.stderr or
                                                 "Unknown flag" in rejected.stderr)
    try:
        check_counts([{"status": "ok", "count": "1"}, {"status": "ok", "count": "2"}])
    except ValueError:
        pass
    else:
        raise AssertionError("count mismatch was accepted")
    assert check_counts([{"status": "timeout"}]) == "no-completed-count"
    print("Unified ablation, native/LP controls, cache defaults and exact-count checks passed")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
