"""Build isolated K-policy experiment binaries from an existing release build."""
from pathlib import Path
import subprocess, shlex, os, sys
isolate = '--isolate' in sys.argv
ROOT=Path(__file__).resolve().parents[2]
os.chdir(ROOT/'build')
d=Path('k-policy')
d.mkdir(exist_ok=True)
def replace(s, old, new):
    if s.count(old)!=1: raise ValueError(f'Expected one occurrence of {old}')
    return s.replace(old,new)
s=Path('../src/core/simplify.cc').read_text()
pos=s.index('struct SimpClock')
s=s[:pos]+r'''
// One original instance per process. Keep the production root counters intact.
struct Policy {
    bool dynamic = std::getenv("RECALC_K") != nullptr;
    uint64_t kv=0, kc=0, updates=0, changedV=0, changedC=0, calls=0;
    uint64_t sb=0, sc=0, sclp=0, rir=0, sb_lp=0, sc_lp=0, rir_lp=0;
    double seconds=0;
    ~Policy() {
        std::fprintf(stderr,"KP %lu %lu %lu %lu %.9f %lu %lu %lu %lu %lu %lu %lu\n",
          calls,updates,changedV,changedC,seconds,sb,sc,sclp,rir,sb_lp,sc_lp,rir_lp);
    }
} policy;
struct RecordStats {
    const SimpStats& stats;
    ~RecordStats() {
        policy.sb=stats.sblp_calls; policy.sc=stats.sc_calls;
        policy.sclp=stats.sclp_calls; policy.rir=stats.rirlp_calls;
        policy.sb_lp=stats.sblp_lp_calls; policy.sc_lp=stats.sclp_lp_calls;
        policy.rir_lp=stats.rirlp_lp_calls;
    }
};
''' + s[pos:]
s=replace(s,'const auto threshold = counter.root_k.k;', 'const auto threshold = policy.kv;')
s=replace(s,'const auto kc = counter.pbins.root.kc;', 'const auto kc = policy.kc;')
s=replace(s,'eligible(m, root.kc,','eligible(m, policy.kc,')
s=replace(s,'SimpStatus rows = SimpStatus::UNCHANGED;', '''RecordStats record_stats{counter.simp_stats};
    ++policy.calls;
    policy.kv=counter.root_k.k;
    policy.kc=counter.pbins.root.kc;
    SimpStatus rows = SimpStatus::UNCHANGED;''')
s=replace(s,'result = bicp(counter, native_conflict);',r'''
    if (policy.dynamic && policy.calls>1) {
        const auto start=std::chrono::steady_clock::now();
        RootStats root;
        // Only touched IDs are reset. Original rows are canonical, with one
        // literal per variable. BRS has already retired satisfied rows.
        static std::vector<uint64_t> degree;
        static std::vector<rs::Var> touched;
        degree.resize(counter.Pos.size());
        std::unordered_map<EqualityGroupID, PBconstraint> mates;
        for (const auto* info:counter.simp_dirty_.scope_rows) {
            checkStop();
            auto view=effectiveRow(*info,&counter.simp_rows_);
            if (!view.active) continue;
            if (info->group!=NO_EQUALITY_GROUP) {
                auto eq=current(counter,*info);
                if(!eq.open) continue;
                auto it=mates.find(info->group);
                if (it==mates.end()) mates.emplace(info->group,std::move(eq.content));
                else {
                    const auto& a=it->second;
                    const auto& b=eq.content;
                    rs::BigVal rhs=-rs::BigVal(a.rhs);
                    std::map<Int,Int> weights;
                    for(size_t i=0;i<a.lits.size();++i) {
                        rhs+=a.coeffs[i]; weights[-a.lits[i]]=a.coeffs[i];
                    }
                    bool same=rhs==b.rhs && a.lits.size()==b.lits.size();
                    for(size_t i=0;same && i<b.lits.size();++i)
                        same=weights[b.lits[i]]==b.coeffs[i];
                    if(same) continue;
                }
            }
            ++root.rows;
            for (auto lit:view.content.lits) {
                auto v=rs::toVar(lit);
                if(counter.Pos[v]!=rs::INF) continue;
                if (!degree[v]++) touched.push_back(v);
                ++root.nnz;
            }
        }
        root.active_vars=touched.size();
        for(auto v:touched) {
            auto n=degree[v];
            root.incidence_wedges+=n*(n-1)/2;
            degree[v]=0;
        }
        touched.clear();
        RootK k;
        k.compute(root);
        policy.kv=k.k;
        policy.kc=root.rows?root.nnz/root.rows:0;
        ++policy.updates;
        policy.changedV+=policy.kv!=counter.root_k.k;
        policy.changedC+=policy.kc!=counter.pbins.root.kc;
        policy.seconds+=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }
    result = bicp(counter, native_conflict);''')
if isolate:
    s=replace(s,'policy.kv=k.k;', 'if (!std::getenv("KEEP_KV")) policy.kv=k.k;')
    s=replace(s,'policy.kc=root.rows?', 'if (!std::getenv("KEEP_KC")) policy.kc=root.rows?')
source='split' if isolate else 'simplify'
(d/(source+'.cc')).write_text(s)
p=Path('../pbsim/pbsim.cc').read_text()
p=replace(p,'''		if (conflict || simplifyNode(conflict).status == SimpStatus::CONFLICT)
			return known(0);''',r'''        if (conflict) return known(0);
        for (int pass=1;;++pass) {
            auto vars=trail.size(),writes=simp_rows_.changes();
            auto result=simplifyNode(conflict);
            std::fprintf(stderr,"PASS %d %zu %lu\n",pass,trail.size()-vars,simp_rows_.changes()-writes);
            if (result.status==SimpStatus::CONFLICT) return known(0);
            if (result.solved || (vars==trail.size() && writes==simp_rows_.changes())
                    || !std::getenv("OUTER_FP")) break;
            if (pass>=100) throw std::runtime_error("outer loop did not converge");
        }''')
def compile_file(name, target):
    flags=' '.join(l.split(' = ')[1] for l in Path(f'CMakeFiles/{target}.dir/flags.make').read_text().splitlines() if ' = ' in l)
    return subprocess.Popen(['c++',*shlex.split(flags),'-I../pbsim','-c',d/(name+'.cc'),'-o',d/(name+'.o')])
jobs=[compile_file(source,'pbmc')]
if not isolate:
    (d/'pbsim.cc').write_text(p)
    jobs.append(compile_file('pbsim','PBSim'))
for job in jobs:
    if job.wait(): raise RuntimeError('Compilation failed')
for target in (['PBCSim'] if isolate else ['PBSim','PBCSim']):
    cmd=Path(f'CMakeFiles/{target}.dir/link.txt').read_text()
    if target=='PBSim': cmd=replace(cmd,'CMakeFiles/PBSim.dir/pbsim/pbsim.cc.o','k-policy/pbsim.o')
    cmd=replace(cmd,'-o '+target,'k-policy/'+source+'.o -o k-policy/'+target+('-parts' if isolate else ''))
    subprocess.run(shlex.split(cmd),check=True)
