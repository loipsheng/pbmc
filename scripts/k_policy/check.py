"""Check all small instances against exhaustive enumeration, including exported OPBs."""
from pathlib import Path
import os
import subprocess
import sys
from analyze import D, read, write
sys.path.insert(0, 'tests/inprocessing')
from mc_oracle import parse_opb

subprocess.run(['c++', '-std=c++17', '-O3', 'scripts/k_policy/oracle.cc', '-o', D/'oracle'], check=True)
cases = (D/'small.txt').read_text().splitlines()
sources = {'original':Path('benchmarks/opb')}
if '--recursive-only' not in sys.argv:
    sources.update({m:D/'pre'/m for m in ('one','fixed','dynamic')})
answers = {}
with (D/'oracle.in').open('w') as stream:
    for name, folder in sources.items():
        for case in cases:
            path = folder/case
            key = name+'/'+case
            first = path.read_text().splitlines()[0]
            if first.startswith('# known_count'):
                answers[key] = int(first.split()[2])
                continue
            n, cs = parse_opb(path)
            rows = []
            for c in cs:
                a = [0]*n
                b = c.rhs
                for term in c.terms:
                    a[term.variable-1] += (-1 if term.negated else 1)*term.coefficient
                    if term.negated:
                        b -= term.coefficient
                for sign in {'>=':[1],'<=':[-1],'=':[1,-1]}[c.comparator]:
                    rows.append([sign*b]+[sign*x for x in a])
            print(key,n,len(rows),file=stream)
            for row in rows:
                print(*row,file=stream)
with (D/'oracle.in').open() as stream:
    output = subprocess.run([D/'oracle'], stdin=stream, text=True, capture_output=True, check=True)
for line in output.stdout.splitlines():
    key, count = line.split()
    answers[key] = int(count)
records = []
groups = [read('rec-'+tag+str(i)) for tag in ('small','parts') for i in range(1,4)]
for case in cases:
    truth = answers['original/'+case]
    values = {mode:answers[mode+'/'+case] for mode in sources}
    assert set(values.values()) == {truth}, (case,values)
    runs = [r for group in groups for r in group[case].values()]
    assert len(runs)==18 and all(int(r['models'])==truth for r in runs),case
    records.append(dict(case=case,**values,recursive_runs=len(runs)))
write('oracle-checked', records)
print(len(records), 'cases verified for', list(sources), 'and 18 recursive runs per case')
