"""Run the isolated K comparison. Each arm reads the same original OPB."""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor, as_completed
import argparse,csv,os,re,subprocess,time
base=Path(__file__).resolve().parents[2]
os.chdir(base)
d=Path('build/k-policy')
ap=argparse.ArgumentParser(description=__doc__)
ap.add_argument('task',choices=['pre','rec'])
ap.add_argument('--jobs',type=int,default=8)
ap.add_argument('--timeout',type=float,default=5)
ap.add_argument('--tag',default='')
ap.add_argument('--list',type=Path)
ap.add_argument('--isolate',action='store_true',help='also test Kv and Kc separately in recursion')
ap.add_argument('--kc-only',action='store_true',help='pair the fixed baseline with Kc-only recalculation')
args=ap.parse_args()
pre=args.task=='pre'
program=d/('PBSim' if pre else 'PBCSim')
if args.isolate or args.kc_only:
    if pre or not args.tag: ap.error('--isolate requires rec and a separate --tag')
    program=d/'PBCSim-parts'
log=d/(args.task+args.tag+'.csv')
baseline=Path('benchmarks/pre')
cases=[ds+'/'+name for ds in ('auction','knapsack','graph') for name in Path('benchmarks',ds+'_order.txt').read_text().splitlines()]
if args.list: cases=args.list.read_text().splitlines()
assert len(cases)==len(set(cases))
if pre and (baseline/'results.csv').exists():
    weight={r['instance']:float(r['preprocessing_s']) for r in csv.DictReader((baseline/'results.csv').open())}
    cases.sort(key=lambda c:-weight.get(c,0))
modes=['one','fixed','dynamic'] if pre else ['fixed','dynamic']
if args.isolate:modes=['fixed','kv','kc','dynamic']
if args.kc_only:modes=['fixed','kc']
stats='visits recalcs kv_changed kc_changed k_seconds sb_calls sc_calls sclp_calls rir_calls sb_lp sc_lp rir_lp'.split()
keys='case mode status seconds models'.split()+stats+(' fixed_vars writes variables rows' if pre else ' actions simp_seconds').split()+['error']
def run(job):
    case,mode=job
    env=os.environ.copy()
    for key in ['RECALC_K','OUTER_FP','KEEP_KV','KEEP_KC']:env.pop(key,None)
    if mode in ('dynamic','kv','kc'):env['RECALC_K']='1'
    if mode=='kv':env['KEEP_KC']='1'
    if mode=='kc':env['KEEP_KV']='1'
    if pre and mode!='one':env['OUTER_FP']='1'
    src=Path('benchmarks/opb')/case
    dest=d/('pre'+args.tag)/mode/case
    cmd=[program]
    if pre:
        dest.parent.mkdir(exist_ok=True,parents=True)
        cmd+=['-output',dest]
    row=dict(case=case,mode=mode)
    try:
        p=subprocess.run([*cmd,src],env=env,capture_output=True,text=True,timeout=args.timeout)
        if p.returncode:raise ValueError((p.returncode,p.stderr[-500:]))
        info=re.search(r'^KP (.+)$',p.stderr,re.M)[1].split()
        assert len(info)==len(stats)
        row.update(zip(stats,info))
        if pre:
            passes=re.findall(r'^PASS (\d+) (\d+) (\d+)$',p.stderr,re.M)
            row.update(status=re.search(r'\b(simplified|direct_count|unsat|unchanged) 1\b',p.stderr)[1],
                       seconds=re.search(r'preprocessing_time (\S+) s',p.stderr)[1],
                       fixed_vars=sum(int(x[1])for x in passes),writes=sum(int(x[2])for x in passes))
            with dest.open() as stream: head=stream.readline()
            if head.startswith('# known_count'):row.update(models=head.split()[2],variables=0,rows=0)
            else:
                n,m=re.findall(r'\d+',head)[:2]
                row.update(variables=n,rows=m)
        else:
            def field(name):return re.search('^'+re.escape(name)+r': (\S+)',p.stdout,re.M)[1]
            row.update(status='ok',seconds=field('Run time (s)'),models=field('Number of solutions'),
                       actions=field('Total actions'),simp_seconds=field('Simplification time (s)'))
    except subprocess.TimeoutExpired:
        row.update(status='timeout',seconds=args.timeout)
    except Exception as e:
        row.update(status='error',error=str(e))
    return row
done=set()
if log.exists():
    with log.open() as f: done={(r['case'],r['mode']) for r in csv.DictReader(f)}
jobs=[]
for i,c in enumerate(cases):
    j=i%len(modes)
    jobs.extend((c,m)for m in modes[j:]+modes[:j] if (c,m) not in done)
start=time.monotonic()
print(log,len(jobs),'pending',flush=True)
with log.open('a') as f, ThreadPoolExecutor(args.jobs) as pool:
    wr=csv.DictWriter(f,fieldnames=keys)
    if f.tell()==0:wr.writeheader()
    for i,future in enumerate(as_completed([pool.submit(run,j) for j in jobs]),1):
        row=future.result();wr.writerow(row);f.flush()
        if row['status']=='error' or pre and row['status']=='timeout':print(row,flush=True)
        if i%100==0 or i==len(jobs):print(i,len(jobs),round(time.monotonic()-start,1),flush=True)
