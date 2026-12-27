"""Rewrites the engine's bindless shader access into fixed bindings and one texture array, into a scratch folder."""
import re,os,sys,glob,shutil
src='/home/user/PlanaEngine/engine/render/shaders/'; dst=os.path.expanduser('~/w/survey/portable/')
shutil.rmtree(dst,ignore_errors=True); os.makedirs(dst)
n=[0]
def balanced(s,i):
    d=0
    for j in range(i,len(s)):
        if s[j]=='[': d+=1
        if s[j]==']':
            d-=1
            if d==0: return j
stats={}
def args(s,i):
    d=0;out=[];st=i+1
    for j in range(i,len(s)):
        if s[j] in '([': d+=1
        if s[j] in ')]':
            d-=1
            if d==0: out.append(s[st:j].strip()); return out,j
        if s[j]==',' and d==1: out.append(s[st:j].strip()); st=j+1
def atomize(s):
    names=set()
    while True:
        m=re.search(r'\bInterlockedAdd\(',s)
        if not m: break
        a,j=args(s,m.end()-1); names.add(re.match(r'\w+',a[0])[0])
        s=s[:m.start()]+(a[2]+' = ' if len(a)>2 else '')+'@@'+a[0]+f'.add({a[1]})'+s[j+1:]
    for nm in names:
        s=re.sub(r'groupshared uint '+nm+r'\b','groupshared Atomic<uint> '+nm,s)
        i=0
        while True:
            m=re.compile(r'(?<!@@)(?<!> )\b'+nm+r'\[').search(s,i)
            if not m: break
            e=balanced(s,m.end()-1); w=re.compile(r'\s*=(?!=)\s*([^;]*);').match(s,e+1)
            if w: r=s[m.start():e+1]+f'.store({w[1]});'; s=s[:m.start()]+r+s[w.end():]; i=m.start()+len(nm)+1
            else: s=s[:e+1]+'.load()'+s[e+1:]; i=m.end()
    return s.replace('@@',''),names
def flat(p,seen):
    out=[]
    for l in open(p).read().split('\n'):
        m=re.match(r'\s*#include\s+"([^"]+)"',l)
        if m and os.path.exists(src+m[1]):
            if m[1] in seen: continue
            seen.add(m[1]); out.append(flat(src+m[1],seen))
        else: out.append(l)
    return '\n'.join(l for l in out if not l.startswith('#pragma once'))
for f in sorted(glob.glob(src+'*.slang')):
    s=flat(f,set()); name=os.path.basename(f); fixed={}; dyn=set()
    arr=dict((m[2],m[1].strip()) for m in re.finditer(r'\[\[vk::binding\(\d, 0\)\]\]\s*([\w<>]+(?:<[^;]*?>)?)\s+(\w+)\[\];',s))
    s=re.sub(r'\[\[vk::binding\(\d, 0\)\]\]\s*[\w<>]+(?:<[^;]*?>)?\s+\w+\[\];\n','',s)
    s=re.sub(r',\s*uint BaseInstance : SV_StartInstanceLocation',', uniform uint BaseInstance_x' if 0 else '',s); s=re.sub(r'\bBaseInstance\b','0u',s)
    out='';i=0
    pat=re.compile(r'\b('+'|'.join(arr)+r')\[') if arr else None
    while pat:
        m=pat.search(s,i)
        if not m: break
        e=balanced(s,m.end()-1); idx=s[m.end():e].strip()
        k=re.fullmatch(r'NonUniformResourceIndex\((.*)\)',idx,re.S)
        if k: idx=k[1].strip()
        out+=s[i:m.start()]; g=re.fullmatch(r'(?:Push|BuildPush|Globals|Data)\.(\w+)',idx)
        if g:
            nm=f'{m[1]}_{g[1]}'; fixed[nm]=arr[m[1]]; out+=nm
        else:
            t=arr[m[1]]; dyn.add((m[1],idx))
            if t=='Sampler2D': out+=f'ArrayTexture({idx})'
            elif t=='SamplerCube': out+=f'ArrayCube({idx})'
            elif 'Shadow' in t: nm=m[1]+'_Dyn'; fixed[nm]=t; out+=nm
            else: nm=m[1]+'_Dyn'; fixed[nm]=t; out+=nm
        i=e+1
    s=out+s[i:] if pat else s
    s=re.sub(r'Sampler2D (\w+) = ArrayTexture\(',r'ArrayTexture \1 = ArrayTexture(',s)
    def strip(s):
        while True:
            m=re.search(r'NonUniformResourceIndex\(',s)
            if not m: return s
            d=1;j=m.end()
            while d: d+={'(':1,')':-1}.get(s[j],0); j+=1
            s=s[:m.start()]+'('+s[m.end():j]+s[j:]
    s=strip(s); s=re.sub(r'\[shader\("\w+"\)\]\n','',s)
    s,atomics=atomize(s)
    for a in atomics:
        if a in fixed: fixed[a]='RWStructuredBuffer<Atomic<uint>>'
    for nm,t in list(fixed.items()):
        if t in('Sampler2D','SamplerCube') and re.search(nm+r'\s*\.(Load|GetDimensions)\(',s):
            s=re.sub(nm+r'(\s*\.(?:Load|GetDimensions)\()',nm+r'_T\1',s); fixed[nm+'_T']='Texture2D<float4>' if t=='Sampler2D' else 'TextureCube<float4>'
    decl=''
    if 'PORTABLE' in s: pass
    for nm,t in fixed.items():
        n[0]+=2; decl+=f'[[vk::binding({n[0]}, 0)]] {t} {nm};\n'
    if re.search(r'Array(Texture|Cube)\(',s): decl='import PortableTextures;\n'+decl
    k=[0]
    def pc(m): n[0]+=2; return f'[[vk::binding({n[0]}, 0)]] ConstantBuffer'
    s=re.sub(r'\[\[vk::push_constant\]\]\s*ConstantBuffer',pc,s)
    # declarations after the last import
    L=s.split('\n'); at=max([q for q,l in enumerate(L) if re.match(r'\s*(__exported )?import|#include',l)]+[-1])+1
    if decl: L.insert(at,decl)
    open(dst+name,'w').write('\n'.join(L)); stats[name]=(len(fixed),sorted(x[1] for x in dyn))
open(dst+'PortableTextures.slang','w').write('''
[[vk::binding(9000, 0)]] Texture2DArray<float4> MaterialArray;
[[vk::binding(9001, 0)]] SamplerState MaterialSampler;
[[vk::binding(9002, 0)]] TextureCubeArray<float4> CubeArray;
[[vk::binding(9003, 0)]] SamplerState CubeSampler;
public struct ArrayTexture {
    public uint Layer;
    public __init(uint InLayer) { Layer = InLayer; }
    public float4 Sample(float2 Uv) { return MaterialArray.Sample(MaterialSampler, float3(Uv, Layer)); }
    public float4 SampleLevel(float2 Uv, float Level) { return MaterialArray.SampleLevel(MaterialSampler, float3(Uv, Layer), Level); }
    public float4 SampleLevel(float2 Uv, float Level, constexpr int2 O) { return MaterialArray.SampleLevel(MaterialSampler, float3(Uv, Layer), Level, O); }
    public float4 SampleBias(float2 Uv, float B) { return MaterialArray.SampleBias(MaterialSampler, float3(Uv, Layer), B); }
    public float4 SampleGrad(float2 Uv, float2 X, float2 Y) { return MaterialArray.SampleGrad(MaterialSampler, float3(Uv, Layer), X, Y); }
    public float4 Load(int3 P) { return MaterialArray.Load(int4(P.xy, Layer, P.z)); }
    public float4 GatherRed(float2 Uv) { return MaterialArray.GatherRed(MaterialSampler, float3(Uv, Layer)); }
    public float4 Gather(float2 Uv) { return MaterialArray.Gather(MaterialSampler, float3(Uv, Layer)); }
    public void GetDimensions(out uint W, out uint H) { uint E; MaterialArray.GetDimensions(W, H, E); }
    public void GetDimensions(out float W, out float H) { uint A, B, E; MaterialArray.GetDimensions(A, B, E); W = A; H = B; }
    public void GetDimensions(uint M, out uint W, out uint H, out uint L) { uint E; MaterialArray.GetDimensions(M, W, H, E, L); }
};
public struct ArrayCube {
    public uint Layer;
    public __init(uint InLayer) { Layer = InLayer; }
    public float4 SampleLevel(float3 D, float Level) { return CubeArray.SampleLevel(CubeSampler, float4(D, Layer), Level); }
};
''')
for k,v in stats.items(): print(k,v)
