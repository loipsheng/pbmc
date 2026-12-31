"""Run stock PBCSim on each changed input, with a 3 second wall limit per mode."""
from concurrent.futures import ThreadPoolExecutor
import csv
import re
import subprocess
from analyze import D, read, write, totals

with (D/'pre-changes.csv').open() as f:
    cases=sorted({r['case'] for r in csv.DictReader(f)})
modes=['one','fixed','dynamic']
jobs=[]
for i,case in enumerate(cases):
    j=i%3
    jobs.extend((case,m) for m in modes[j:]+modes[:j])

def solve(job):
    case,mode=job
    try:
        p=subprocess.run(['./PBCSim', D/'pre'/mode/case],timeout=3,check=True,text=True,capture_output=True)
    except subprocess.TimeoutExpired:
        return dict(case=case,mode=mode,status='timeout',seconds=3,models='',actions='')
    def field(name):
        return re.search('^'+re.escape(name)+r': (\S+)',p.stdout,re.M)[1]
    return dict(case=case,mode=mode,status='ok',seconds=float(field('Run time (s)')),
                models=field('Number of solutions'),actions=int(field('Total actions')))

with ThreadPoolExecutor(14) as pool:
    results=list(pool.map(solve,jobs))
write('downstream',results)
pairs={c:{} for c in cases}
for r in results:pairs[r['case']][r['mode']]=r
for case,b in pairs.items():
    assert len({r['models'] for r in b.values() if r['models']})<=1,case
common=[b for b in pairs.values() if all(r['status']=='ok' for r in b.values())]
report=[]
for m in modes:
    rows=[b[m] for b in pairs.values()]
    report.append(dict(mode=m,n=len(rows),solved=sum(r['status']=='ok' for r in rows),
                       capped_seconds=sum(r['seconds'] for r in rows),
                       common=len(common),common_seconds=sum(b[m]['seconds'] for b in common),
                       actions=sum(b[m]['actions'] for b in common)))
write('downstream-summary',report)
print(report)
