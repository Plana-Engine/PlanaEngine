import sys,json,os; sys.path.insert(0,"../city-alley/scratch"); from worm import cap; from PIL import Image
P="engine/render/shaders/"; keep={f:open(P+f,encoding="utf8").read() for f in("LocalLighting.slang","PbrLit.slang")}
B="Sum += EvaluatePbrDirectLight(Surface, L, Radiance);"; I="FinalHdr = DirectLighting + Ambient + Emissive;"
def go(k,f,a,b,scene="tmp_gap"):
  o=keep[f]
  if a: assert o.count(a)==1,k; open(P+f,"w",encoding="utf8",newline="\n").write(o.replace(a,b))
  try: cap("u_"+k,{},scene=scene)
  finally: open(P+f,"w",encoding="utf8",newline="\n").write(o)
go("noambient","PbrLit.slang",I,"FinalHdr = DirectLighting + Emissive;")
go("nolocalhdr","PbrLit.slang",I,"Surface.DiffuseAlbedo = float3(0.0); Surface.HighlightShare = 0.0; FinalHdr = DirectLighting + Ambient + Emissive;")
s=json.load(open("content/local/scenes/tmp_w_nolink/lookdev_night.scene.json",encoding="utf8")); s["entities"]=[e for e in s["entities"] if not e["name"].startswith("industrial_wall_lamp")]
os.makedirs("content/local/scenes/tmp_w_bare",exist_ok=True); json.dump(s,open("content/local/scenes/tmp_w_bare/lookdev_night.scene.json","w",encoding="utf8")); go("bare",'PbrLit.slang',None,None,"tmp_w_bare")
go("allspec","PbrLit.slang",I,"Surface.DiffuseAlbedo = float3(0.5); FinalHdr = Emissive;")
L=("noambient","nolocalhdr","bare","allspec"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm5.png")
