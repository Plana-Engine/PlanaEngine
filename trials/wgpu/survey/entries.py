import re,glob
root='/home/user/PlanaEngine/'
out=[]
for f in sorted(glob.glob(root+'engine/render/src/RendererPipelines*.cpp')):
    s=open(f).read()
    for m in re.finditer(r'\b(Stage|RayQueryStage)\(\s*"([^"]+)",\s*"([^"]+)",\s*"([^"]+)",\s*ShaderStage::(\w+),\s*"([^"]+)"',s):
        out.append((m[1]=='RayQueryStage',root+'engine/render/shaders/'+m[3],m[4],m[5],m[6]))
for ray,p,e,s,d in out: print(int(ray),p,e,s,d,sep='\t')
