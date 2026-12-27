import re,glob,subprocess
from concurrent.futures import ThreadPoolExecutor
def al(o,a): return (o+a-1)//a*a
prim={'f32':(4,4),'i32':(4,4),'u32':(4,4),'atomic<u32>':(4,4)}
def tsize(t,S):
    t=t.strip()
    if t in prim: return prim[t]
    m=re.match(r'vec([234])<\w+>$|vec([234])[fiu]$',t)
    if m:
        n=int(m[1] or m[2]); return (n*4,8 if n==2 else 16)
    m=re.match(r'mat(\d)x(\d)<f32>$',t)
    if m: c,r=int(m[1]),int(m[2]); a=8 if r==2 else 16; return (c*al(r*4,a),a)
    m=re.match(r'array<(.*),\s*(?:i32\()?(\d+)\)?>$',t)
    if m: s,a=tsize(m[1],S); return (int(m[2])*al(s,a),a)
    if t in S: return layout(S[t],S)[1:]
    raise KeyError(t)
def layout(mem,S):
    o=0;A=1;off=[]
    for a0,n,t in mem:
        s,a=tsize(t,S)
        if a0:a=int(a0)
        o=al(o,a);off.append((n,o));o+=s;A=max(A,a)
    return off,al(o,A),A
W={};P={}
for f in glob.glob('outp/*.wgsl'):
    x=open(f).read()
    S={m[1]:re.findall(r'(?:@align\((\d+)\)\s*)?(\w+)\s*:\s*(.+?),?\s*\n',re.sub(r'@(?:builtin|location|interpolate)\([^)]*\)\s*','',m[2])+'\n') for m in re.finditer(r'struct (\w+)\s*\{(.*?)\n?\}',x,re.S)}
    for n,m in S.items():
        if 'std' not in n and 'scalar' not in n: continue
        try: off,s,a=layout(m,S)
        except KeyError as e: continue
        W[re.sub(r'_(std\w+|scalar\w*|natural)?_?\d*$','',n).split('_std')[0]]=([(re.sub(r'_\d+$','',k),o) for k,o in off],s)
def dis(f): return subprocess.run(['spirv-dis','--raw-id','--no-header',f],capture_output=True,text=True).stdout
with ThreadPoolExecutor(4) as e: T=list(e.map(dis,glob.glob('outp/*.spv')))
for x in T:
    nm=dict(re.findall(r'OpName %(\d+) "([^"]+)"',x)); mn={}
    for i,k,n in re.findall(r'OpMemberName %(\d+) (\d+) "([^"]+)"',x): mn[i,int(k)]=n
    of={}
    for i,k,o in re.findall(r'OpMemberDecorate %(\d+) (\d+) Offset (\d+)',x): of.setdefault(i,{})[int(k)]=int(o)
    st={}
    for r,s in re.findall(r'OpDecorate %(\d+) ArrayStride (\d+)',x):st[r]=int(s)
    el=dict((e,st.get(r)) for r,e in re.findall(r'%(\d+) = OpTypeRuntimeArray %(\d+)',x))
    for i,d in of.items():
        n=nm.get(i,'').split('_std')[0].split('_scalar')[0].split('_natural')[0]
        P[n]=([(mn.get((i,k)),o) for k,o in sorted(d.items())],el.get(i))
same=[];diff=[]
for n in sorted(set(W)&set(P)):
    ok=[o for _,o in W[n][0]]==[o for _,o in P[n][0]] and (P[n][1] in (None,W[n][1]))
    (same if ok else diff).append((n,P[n][1],W[n][1]))
print(len(W),len(P),'same',len(same),'diff',len(diff));print('SAME',[s[0] for s in same]);print('DIFF (scalar stride, wgsl size)',diff);print('unmatched',sorted(set(W)-set(P))[:20])
