#!/usr/bin/env python3
"""check_align.py <ninja build dir> <PC binary>: extern globals the compiler takes for better aligned than they are.

Compiles every C file of the game and the port to LLVM IR with its own flags (seconds), and compares the alignment
assumed for each external global with its address in the linked binary. Exit 1 on any hit: add DATA_ALIGN4
(include/common.h) to the declaration. It sees declarations only, not a pointer cast to a more aligned type."""
import json,subprocess,sys,re,shlex,os
from concurrent.futures import ThreadPoolExecutor
if len(sys.argv)!=3: sys.exit(__doc__)
b,binary=sys.argv[1:3]
addr={}
for l in subprocess.run(['nm',binary],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)==3 and p[1] in 'BbDdRrCVv': addr[p[2]]=int(p[0],16)
db=json.loads(subprocess.run(['ninja','-C',b,'-t','compdb'],capture_output=True,text=True).stdout)
cmds=[e for e in db if e['file'].endswith('.c') and ' -c ' in e['command'] and '/_deps/' not in e['file'] and '_unlinked.dir' not in e['command']]   # compiled, never linked: LINK.md
seen=set(); jobs=[]; absent=[]
for e in cmds:
    if e['file'] in seen: continue
    seen.add(e['file']); (jobs if os.path.exists(os.path.join(e['directory'],e['file'])) else absent).append(e)
def run(e):
    a=shlex.split(e['command']); a=a[:a.index('&&')] if '&&' in a else a
    o=a.index('-o'); del a[o:o+2]
    for f in ('-MD','-MMD'): a=[x for x in a if x!=f]
    for f in ('-MF','-MT'):
        if f in a: i=a.index(f); del a[i:i+2]
    r=subprocess.run(a+['-S','-emit-llvm','-O0','-g0','-w','-o','-'],cwd=e['directory'],capture_output=True,text=True)
    if r.returncode: return e['file'],None
    return e['file'],[(m[1],int(m[3]),m[2]) for m in re.finditer(r'^@"?([\w.$\x01]+)"? = external (?:[\w()]+ )*?(?:global|constant) (.*), align (\d+)$',r.stdout,re.M)]
bad={}; fails=[]; unlinked=set()
with ThreadPoolExecutor(8) as ex:
    for f,g in ex.map(run,jobs):
        if g is None: fails.append(f); continue
        for n,al,t in g:
            if n not in addr: unlinked.add(n)
            if n in addr and addr[n]%al: bad.setdefault((n,al,t),set()).add(os.path.basename(f))
for e in absent: print('not generated yet (build every target first):',e['file'])
for f in fails: print('does not compile:',f)
print(len(unlinked),'externals are not in the binary (modules that are compiled but not linked, libraries)')
for (n,al,t),fs in sorted(bad.items()): print(f'{n} assumed {al} is {addr[n]%16:x} {t} in {len(fs)}: {",".join(sorted(fs)[:4])}')
if not jobs: sys.exit('no C files found in '+b)
print(f'check_align: {len(jobs)} files, '+(f'{len(bad)} misaligned' if bad else 'clean'))
sys.exit(1 if bad or fails or absent else 0)
