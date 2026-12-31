#!/usr/bin/env python3
"""Ablation-isolated overlay propagation, guarded rollback and LP result regressions."""
from __future__ import annotations
import argparse
import itertools
import re
import subprocess
import sys
import tempfile
from pathlib import Path
sys.dont_write_bytecode = True
from mc_oracle import count_models


def formula(mask, guarded):
    def lit(v, negative=False):
        return ('~' if bool(mask & (1 << (v-1))) ^ negative else '') + f'x{v}'
    rows = [f'+3 {lit(1)} +2 {lit(2)} +1 {lit(3)} >= 3 ;']
    for a,b in itertools.product((False,True),repeat=2):
        # Without the guard, summing the helpers yields lit(2) >= 1/2.
        rows.append(f'+2 {lit(2)} +1 {lit(4,a)} +1 {lit(5,b)} '+
                    (f'+2 {lit(6)} ' if guarded else '') + '>= 2 ;')
    return f'* #variable= {8 if guarded else 7} #constraint= 5\n'+'\n'.join(rows)+'\n'


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--solver',required=True,type=Path)
    solver=parser.parse_args().solver.resolve()
    profiles=[set(), {2}, {6}, {10}, {3,4}, {9}, {3,4,6}, set(range(1,11))]
    checked=0
    with tempfile.TemporaryDirectory(prefix='pbmc-pipeline-') as directory:
        path=Path(directory)/'instance.opb'
        for mask,guarded in itertools.product((0,1,2,8,19),(False,True)):
            path.write_text(formula(mask,guarded))
            expected=count_models(path)
            for cache,enabled in itertools.product((0,20),profiles):
                disabled=':'.join(str(i) for i in range(1,11) if i not in enabled)
                result=subprocess.run([str(solver),'-heuristic=legacy','-vs=0',
                    f'-cache-max-cells={cache}',f'-ablation={disabled}',str(path)],
                    capture_output=True,text=True,timeout=20)
                match=re.search(r'^c s exact arb int (\d+)$',result.stdout,re.M)
                if result.returncode or not match or int(match[1])!=expected:
                    raise AssertionError(f'{mask}/{guarded}/{cache}/{enabled}: oracle={expected}\n'
                                         f'{path.read_text()}\n{result.stdout}\n{result.stderr}')
                if any(f'{rule} exact checks' in result.stdout for rule in ('SB-LP','SC-LP','RIR-LP')):
                    raise AssertionError('secondary PB verification still exposed')
                if not guarded and enabled=={6} and not re.search(
                        r'^c o SC-LP coefficients\s+=\s+[1-9]',result.stdout,re.M):
                    raise AssertionError('SC-LP did not publish a coefficient rewrite')
                checked+=1
        # The coefficient passes leave redundant rows for RIR-LP.
        path.write_text("* #variable= 5 #constraint= 3\n"
                        "+1 x1 +1 x2 +1 x3 >= 1 ;\n"
                        "+1 x2 +1 x3 +1 x4 >= 1 ;\n"
                        "+1 x2 +1 x3 >= 1 ;\n")
        expected = count_models(path)
        for rule, deletion in itertools.product((5, 6), (False, True)):
            enabled = {rule, 10} if deletion else {rule}
            disabled = ":".join(str(i) for i in range(1, 11) if i not in enabled)
            result = subprocess.run([str(solver), "-heuristic=legacy",
                f"-ablation={disabled}", str(path)], capture_output=True, text=True, timeout=20)
            name = "SC" if rule == 5 else "SC-LP"
            removed = 2 if deletion else 0
            if (result.returncode or f"c s exact arb int {expected}\n" not in result.stdout
                    or not re.search(rf"^c o {name} commits\s+=\s+0\s*$", result.stdout, re.M)
                    or not re.search(rf"^c o RIR-LP removed rows\s+=\s+{removed}\s*$",
                                     result.stdout, re.M)):
                raise AssertionError(f"{name}/{deletion}: expected count {expected}\n"
                                     f"{result.stdout}\n{result.stderr}")
            checked += 1
    print(f'Simplification pipeline: {checked} exhaustive-count comparisons passed')
    return 0

if __name__=='__main__':
    raise SystemExit(main())
