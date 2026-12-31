"""Choose samples before looking at solver results, balanced by family and size."""
from pathlib import Path
import csv,collections,os,random
os.chdir(Path(__file__).resolve().parents[2])
d=Path('build/k-policy')
strata=collections.defaultdict(list)
small=[]
for r in csv.DictReader(Path('docs/inprocessing/pbcsim_opb_features_20261224.csv').open()):
    ds=r['dataset']
    if ds not in ('auction','knapsack','graph'):continue
    case=str(Path(r['path']).relative_to('benchmarks/opb'))
    n=int(r['declared_n'])
    strata[ds,r['subtype']].append((n,int(r['rows']),case))
    if n<=20:small.append(case)
cases=[]
for (ds,sub),rows in sorted(strata.items()):
    rows.sort()
    size=20 if ds=='graph' else 120
    cases.extend(rows[(2*i+1)*len(rows)//(2*size)][2] for i in range(size))
assert len(set(cases))==360 and len(set(small))==118
random.Random(20261231).shuffle(cases)
for name,group in [('sample',cases),('small',small)]:
    (d/(name+'.txt')).write_text(''.join(x+'\n' for x in group))
