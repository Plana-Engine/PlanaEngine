import sys; sys.path.insert(0,"../city-alley/scratch"); from worm import cap; from PIL import Image
F="engine/render/shaders/LocalLighting.slang"; o=open("scratch/LL.bak",encoding="utf8").read()
A="if (!EvaluatePointOrSpotLight(Light, P, L, Radiance) || dot(Surface.N, L) <= 0.0) {"; B="Sum += EvaluatePbrDirectLight(Surface, L, Radiance);"
assert o.count(A)==1 and o.count(B)==1
V={"noskip":o.replace(A,"if (!EvaluatePointOrSpotLight(Light, P, L, Radiance)) {"),"diffuse":o.replace(B,"Sum += saturate(dot(Surface.N, L)) * Surface.DiffuseAlbedo / Pi * Radiance;"),"noshadow":o.replace("Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);\n        if (HasSource)","if (HasSource)"),"soft":o.replace(B,"Sum += EvaluatePbrDirectLight(Surface, L, Radiance) * float(dot(Surface.N, L) > 0.02);")}
try:
  for k,t in V.items():
    assert t!=o,k; open(F,"w",encoding="utf8",newline="\n").write(t); cap("t_"+k,{})
finally: open(F,"w",encoding="utf8",newline="\n").write(o)
c=Image.new("RGB",(1920,1080))
for i,k in enumerate(V): c.paste(Image.open(f"scratch/lookdev/worm_t_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm4.png")
