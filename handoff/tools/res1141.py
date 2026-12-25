# Resolves what A (#1164) and #1141 both changed. Run in the worktree during `git merge origin/main`, after #1141 is in main.
# Usage: res1141.py <root> <ours commit> <theirs commit>; prints what is left to do by hand.
import re,subprocess,sys
R,OURS,THEIRS=sys.argv[1:4]; left=[]
def git(c,p): return subprocess.run(['git','show',f'{c}:{p}'],capture_output=True,check=True).stdout.decode('utf8')
def rd(p): return open(f'{R}/{p}',encoding='utf8').read()
def wr(p,s):
    open(f'{R}/{p}','w',encoding='utf8',newline='\n').write(s)
    n=s.count('<<<<<<< '); print(f'{p}: {n} left'); n and left.append(p)
B=re.compile(r'^<<<<<<< [^\n]*\n(.*?)^=======\n(.*?)^>>>>>>> [^\n]*\n',re.S|re.M)
def blocks(p,*how):  # how: a function (ours, theirs) -> text for each block in order
    s=rd(p); f=B.findall(s); assert len(f)==len(how),(p,len(f),len(how)); i=iter(how); wr(p,B.sub(lambda m: next(i)(m[1],m[2]),s))
both=lambda o,t:o+t
S='engine/render/shaders/'
blocks(S+'PbrCommon.slang',both)
# The tracing half of #1141's RayHitShading.slang goes to SceneRays.slang, with A's ray mask as an argument.
t=git(THEIRS,S+'RayHitShading.slang'); a=t.index('// The corners of the triangle a ray hit'); b=t.index('void TraceScene<')
o=git(OURS,S+'SceneRays.slang'); x=o.index('// Whether a ray stops at a triangle'); y=o.index('void TraceScene<')
wr(S+'SceneRays.slang',(o[:x]+t[a:b]+o[y:]).replace('// Traces the ray scene. The including file sets SceneRayMask to the meshes its rays can hit.','// Traces the ray scene. The mask of a ray is made of the RayMask values of the meshes it can hit.'))
blocks(S+'RayHitShading.slang',lambda o,t:'// Lights the surface a ray hits: probe rays and reflection rays share it. The including file sets SceneRayMask to the\n// meshes its rays can hit.\n#include "SceneRays.slang"\n')
line='[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];\n'
for f in('SunVisibility','PanelVisibility'):
    s=rd(S+f+'.slang'); k='[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];\n'; assert s.count(k)==1
    wr(S+f+'.slang',s if line in s else s.replace(k,k+line))
blocks('engine/render/src/RendererScene.cpp',both)
# Captures now come after the main view's GI lookup is bound: a face must not read that screen texture.
p='engine/render/src/RendererReflectionProbes.cpp'; q=rd(p); k='        FaceGlobals.SunVisibilityBindless = rhi::Device::InvalidBindlessIndex;\n'; assert q.count(k)==1
if 'FaceGlobals.GiLookupBindless' not in q: wr(p,q.replace(k,k+k.replace('SunVisibility','GiLookup')))
blocks('engine/render/src/ShaderLoader.h',both)
blocks('engine/render/src/ShaderLoaderSlang.cpp',lambda o,t:t)
p='engine/render/src/ShaderLoaderSlang.cpp'; s=rd(p); k='{"FragmentMain", "FragmentMainTransparent"}'; assert s.count(k)==1; wr(p,s.replace(k,'CustomSurfaceEntryPoints'))
p='tests/render/TestShaderCooking.cpp'; s=rd(p); k='    constexpr std::array<std::string_view, 2> EntryPoints{"FragmentMain", "FragmentMainTransparent"};\n'
if k in s: s=s.replace(k,'').replace('for (const std::string_view EntryPoint : EntryPoints)','for (const std::string_view EntryPoint : plana::render::CustomSurfaceEntryPoints)')
wr(p,s)
blocks('tools/cooker/src/GltfMeshCooker.cpp',lambda o,t:t+'    EmissionSum Emission;\n')
p='tools/cooker/src/GltfCookJob.h'; s=rd(p)
wr(p,B.sub(lambda m: m[1][m[1].index('// The emission of a mesh'):]+m[2] if 'EmissionSum' in m[1] else m[0],s))
# One test of #1141 before A's first one.
p='tests/render/TestCustomSurfaceShader.cpp'; o=git(OURS,p); t=git(THEIRS,p)
a=t.index('TEST_CASE("Occlusion culling keeps what shows'); b=t.index('\n}\n',a)+3
k=o.index('TEST_CASE(\n    "Reflections see the roughness'); inc=lambda s:set(re.findall(r'^#include .*$',s,re.M))
print('  includes only in theirs:',inc(t)-inc(o)); wr(p,o[:k]+t[a:b]+'\n'+o[k:])
print('by hand:',left)
