"""Paired analyses for the PBSim and PBCSim K-policy experiments."""
from collections import defaultdict, Counter
import csv
import filecmp
import os
from pathlib import Path
import statistics
import sys

os.chdir(Path(__file__).resolve().parents[2])
D = Path('build/k-policy')
DATASETS = ('auction', 'knapsack', 'graph', 'all')
LP = ('sb_lp', 'sc_lp', 'rir_lp')


def read(tag):
    pairs = defaultdict(dict)
    with (D / (tag + '.csv')).open() as src:
        for r in csv.DictReader(src):
            case, mode = r['case'], r['mode']
            assert mode not in pairs[case] and not r['error'], r
            pairs[case][mode] = r
    return pairs


def write(tag, rows):
    with (D / (tag + '.csv')).open('w') as dest:
        writer = csv.DictWriter(dest, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)


def select(data, ds):
    return [v for k, v in data.items() if ds == 'all' or k.startswith(ds + '/')]


def totals(rows):
    num = {k:sum(int(r[k]) for r in rows) for k in
           ('visits','recalcs','kv_changed','kc_changed','sb_calls','sc_calls',
            'sclp_calls','rir_calls',*LP)}
    return {'seconds':round(sum(float(r['seconds']) for r in rows), 6),
            'k_seconds':round(sum(float(r['k_seconds']) for r in rows), 6),
            'lp':sum(num[k] for k in LP), **num}


def preprocess():
    data = read('pre')
    assert len(data) == 3500
    modes = ('one','fixed','dynamic')
    changes = []
    baseline = Path('benchmarks/pre')
    baseline_checked = 0
    for case, pair in data.items():
        assert pair.keys() == set(modes) and all(r['status'] not in ('timeout','error') for r in pair.values()), case
        assert len({r['models'] for r in pair.values() if r['models']}) <= 1, case
        output = {m:D/'pre'/m/case for m in modes}
        if (baseline/case).exists():
            assert filecmp.cmp(output['one'],baseline/case,shallow=False), case
            baseline_checked += 1
        for m in modes:
            r = pair[m]
            r['diff'] = not filecmp.cmp(output[m],output['one'],shallow=False)
            r['diff_fixed'] = not filecmp.cmp(output[m],output['fixed'],shallow=False)
            if r['diff'] or m=='dynamic' and r['diff_fixed']:
                changes.append({'case':case, 'mode':m,'diff_one':r['diff'],'diff_fixed':r['diff_fixed'],
                                'fixed_delta':int(r['fixed_vars'])-int(pair['one']['fixed_vars']),
                                'rows_delta':int(r['rows'])-int(pair['one']['rows']),
                                'passes':r['visits'],'status':r['status']})
    print('Production single-pass outputs checked:',baseline_checked)
    result=[]
    for ds in DATASETS:
        pairs=select(data,ds)
        for m in modes:
            rows=[p[m] for p in pairs]
            result.append(dict(dataset=ds,mode=m,n=len(rows),**totals(rows),
                               output_diff_one=sum(r['diff'] for r in rows),
                               output_diff_fixed=sum(r['diff_fixed'] for r in rows),
                               fixed_vars=sum(int(r['fixed_vars']) for r in rows),
                               rows=sum(int(r['rows']) for r in rows),
                               terminals=sum(bool(r['models']) for r in rows),
                               max_passes=max(int(r['visits']) for r in rows)))
    write('pre-summary',result)
    if changes:write('pre-changes',changes)


def recursive(tag='rec'):
    data=read(tag)
    modes=['fixed','kc' if tag=='rec-kc' else 'dynamic']
    assert len(data)==360
    result=[]
    for case,pair in data.items():
        assert pair.keys()==set(modes)
        assert all(r['status'] in ('ok','timeout') for r in pair.values())
        assert len({r['models'] for r in pair.values() if r['models']})<=1,case
    for ds in DATASETS:
        pairs=select(data,ds)
        common=[p for p in pairs if all(r['status']=='ok' for r in p.values())]
        for mode in modes:
            all_rows=[p[mode] for p in pairs]
            rows=[p[mode] for p in common]
            solved=sum(r['status']=='ok' for r in all_rows)
            result.append(dict(dataset=ds, mode=mode, n=len(pairs), solved=solved,
                               only_solved=solved-len(common), timeout=len(pairs)-solved,
                               capped_seconds=round(sum(float(r['seconds']) for r in all_rows),6),
                               common=len(common), **totals(rows),
                               actions=sum(int(r['actions']) for r in rows),
                               simplification_s=round(sum(float(r['simp_seconds']) for r in rows),6)))
    write(tag+'-summary',result)


def small(label):
    data=[read('rec-'+label+str(i)) for i in (1,2,3)]
    assert all(len(b)==118 for b in data)
    modes = ['fixed','dynamic'] if label=='small' else ['fixed','kv','kc','dynamic']
    result=[]
    for ds in DATASETS:
        for m in modes:
            reps=[]
            for block in data:
                rows=[p[m] for p in select(block,ds)]
                assert all(r['status']=='ok' for r in rows)
                reps.append(dict(n=len(rows),**totals(rows),actions=sum(int(r['actions']) for r in rows)))
            result.append(dict(dataset=ds,mode=m,**{k:statistics.median(r[k] for r in reps) for k in reps[0]}))
    write('rec-'+label+'-summary',result)


if __name__=='__main__':
    for task in sys.argv[1:] or ['small','parts','rec','pre']:
        if task=='pre':preprocess()
        elif task in ('rec','rec-kc'):recursive(task)
        else:small(task)
