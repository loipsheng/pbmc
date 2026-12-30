#!/usr/bin/env python3
"""Check product/sum counting and conflict backjumps against exhaustive enumeration.

An optional EDPLLSim binary provides a second implementation of the same inputs.
Its optional LP passes are disabled to isolate decomposition/enumeration semantics.
"""
from __future__ import annotations

import argparse
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from mc_oracle import count_models, parse_opb
from run_gate_4b import count, stat
from run_simplify_design import formula

OPTIONAL = tuple(range(1, 11))
OFF = ':'.join(map(str, OPTIONAL))
LABELS = ('BICP', 'CS', 'GCD', 'Cardinality', 'SC', 'RPR', 'RSR', 'RUP',
          'SB-LP', 'SC-LP', 'RIR-LP')


def edpllsim_input(path: Path) -> str:
    n, constraints = parse_opb(path)
    rows = []
    for row in constraints:
        coefficients = [0] * n
        constant = 0
        for term in row.terms:
            coefficients[term.variable - 1] += (-1 if term.negated else 1) * term.coefficient
            if term.negated:
                constant += term.coefficient
        rhs = row.rhs - constant
        if row.comparator in ('<=', '='):
            rows.append([*coefficients, rhs])
        if row.comparator in ('>=', '='):
            rows.append([-c for c in coefficients] + [-rhs])
    return (f'{n} {len(rows)}\n' + '0 1\n' * n +
            ''.join(' '.join(map(str, row)) + '\n' for row in rows))


def run(solver: Path, path: Path, *options: str):
    return subprocess.run([str(solver), '-vs=0', *(['-heuristic=legacy'] if not any(o.startswith('-heuristic=') for o in options) else []), *options, str(path)],
                          capture_output=True, text=True, timeout=20)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument('--solver', required=True, type=Path)
    parser.add_argument('--reference', type=Path)
    parser.add_argument('--random-cases', type=int, default=96)
    args = parser.parse_args()
    solver = args.solver.resolve()
    cases = Path(__file__).resolve().parent / 'cases'
    profiles = [(f'-cache-max-cells={cache}', f'-ablation={OFF}', jump)
                for cache in (0, 20)
                for jump in ('-no-bj', '-bjthd=0.99')]
    profiles += [('-cache-max-cells=20', f'-ablation={OFF}', f'-heuristic={heuristic}')
                 for heuristic in ('legacy', 'wdeg', 'wdeg-p')]
    profiles += [('-cache-max-cells=20', '-no-simp-learn', '-bjthd=0.99'),
                 ('-cache-max-cells=20', '-no-bj'),
                 ('-cache-max-cells=20', '-bjthd=0.99'),
                 ('-cache-max-cells=0', '-bjthd=0.99')]
    checked = references = jumps = fallbacks = 0
    zero = nonzero = 0
    with tempfile.TemporaryDirectory(prefix='pbmc-main-loop-') as directory:
        root = Path(directory)
        paths = [cases / name for name in ('backjump_without_lit.opb',
                 'rpr_opposite_root.opb', 'rpr_opposite_guarded.opb', 'two_components.opb',
                 'signed_equality.opb')]
        bodies = {
            # Branch x1=0 is free, x1=1 forces an UNSAT weighted subsystem;
            # the independent OR component and unused variables multiply counts.
            'guarded_product': '* #variable= 11 #constraint= 4\n' +
                (cases / 'rpr_opposite_guarded.opb').read_text().split('\n', 1)[1] +
                '+1 x8 +1 x9 >= 1 ;\n',
            'empty': '* #variable= 11 #constraint= 0\n',
            'forced': '* #variable= 11 #constraint= 2\n+1 x1 >= 1 ;\n+1 ~x2 >= 1 ;\n',
            'tautology': '* #variable= 11 #constraint= 1\n+2 x1 +2 ~x1 >= 2 ;\n',
            'contradiction': '* #variable= 11 #constraint= 2\n+1 x1 >= 1 ;\n+1 ~x1 >= 1 ;\n',
        }
        for name, body in bodies.items():
            path = root / f'{name}.opb'
            path.write_text(body)
            paths.append(path)
        rng = random.Random(0x20261216)
        for index in range(args.random_cases):
            path = root / f'random_{index:03d}.opb'
            body = formula(rng, index)
            # Unused variables exercise the free-variable factor after simplification.
            if index % 4 == 0:
                n, rest = body.split('\n', 1)
                n = re.sub(r'#variable= (\d+)', lambda m: f'#variable= {int(m[1]) + 2}', n)
                body = n + '\n' + rest
            path.write_text(body)
            paths.append(path)
        for path in paths:
            expected = count_models(path)
            zero += expected == 0
            nonzero += expected > 0
            for profile in profiles:
                label = f'{path.name}/{profile}'
                result = run(solver, path, *profile)
                actual = count(result, label)
                if actual != expected:
                    raise AssertionError(f'{label}: got {actual}, oracle {expected}\n'
                                         f'{path.read_text()}\n{result.stdout}')
                if 'c o [Statistics]' in result.stdout:
                    jumps += stat(result.stdout, 'backjumps', label)
                    fallbacks += stat(result.stdout, 'analysis fallbacks', label)
                elif 'Solved by simplification.' not in result.stdout:
                    raise AssertionError(f'{label}: missing search/preprocessing result')
                checked += 1
                if path.stem in ('empty', 'forced', 'tautology'):
                    for rule in LABELS:
                        if stat(result.stdout, f'{rule} calls', label) != 0:
                            raise AssertionError(f'{label}: solved formula ran {rule}')
            if args.reference:
                converted = root / 'reference.in'
                converted.write_text(edpllsim_input(path))
                for cache in (0, 100000):
                    result = subprocess.run([str(args.reference.resolve()), str(converted),
                            '-heur=1', '-ablation=6:7', f'-cache-limit={cache}'],
                            capture_output=True, text=True, timeout=20)
                    match = re.search(r'^Number of solutions: (\d+)', result.stdout, re.MULTILINE)
                    if result.returncode or not match or int(match[1]) != expected:
                        raise AssertionError(f'EDPLLSim/{path.name}: oracle={expected}\n'
                                             f'{result.stdout}\n{result.stderr}\n{converted.read_text()}')
                    references += 1
        # One switch disables the merged pass; BRS remains mandatory.
        fixture = cases / 'backjump_without_lit.opb'
        for disabled in ('3', '3:3'):
            result = run(solver, fixture, f'-ablation={disabled}')
            if count(result, disabled) != count_models(fixture):
                raise AssertionError(f'ablation changed the count: {disabled}')
            if any(stat(result.stdout, f'{name} calls', disabled) != 0 for name in ('CS', 'GCD')):
                raise AssertionError(f'combined ablation did not disable both passes: {disabled}')
            if stat(result.stdout, 'BRS calls', disabled) == 0:
                raise AssertionError('baseline BRS was disabled')
        for invalid in ('0', '11', '12'):
            result = run(solver, fixture, f'-ablation={invalid}')
            if result.returncode == 0 or 'unknown -ablation rule ID' not in result.stderr:
                raise AssertionError(f'invalid ablation ID was accepted: {invalid}')
        if not jumps or not fallbacks or not zero or not nonzero:
            raise AssertionError('did not exercise SAT, UNSAT, backjump and chronological fallback')
    print(f'Main loop: {checked} exhaustive-count checks, {references} EDPLLSim checks; '
          f'SAT={nonzero}, UNSAT={zero}, backjumps={jumps}, analysis fallbacks={fallbacks}')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
