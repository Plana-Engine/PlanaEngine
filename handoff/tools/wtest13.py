src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
END="    PbrFragmentOutput Out;\n    Out.HdrColor = float4(max(FinalHdr, float3(0.0, 0.0, 0.0)), BaseColor.a);\n    Out.Velocity = Velocity;"
def out(name,e): go(name,"PbrLit.slang",END,"    PbrFragmentOutput Out;\n    Out.HdrColor = float4("+e+", BaseColor.a);\n    Out.Velocity = Velocity;")
M="max(FinalHdr, float3(0.0))"
out("f_scale","(any(asint(Instance.EmissionScale) != asint(1.0)) ? float3(1.0, 0.0, 0.0) : "+M+")")
out("f_nits","(any(asint(Material.EmissiveNitsAndNormalScale.xyz) != 0) ? float3(0.0, 1.0, 0.0) : "+M+")")
out("f_emis","(any(asint(EmissiveNits) != 0) ? float3(0.0, 0.0, 1.0) : "+M+")")
out("f_src","(Instance.SourceOfLight != 0xFFFFFFFFu ? float3(1.0, 0.0, 1.0) : "+M+")")
L=("scale","nits","emis","src"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_f_{k}/night_plaster.png").convert("RGB").resize((960,540)),((i%2)*960,i//2*540))
c.save("scratch/worm16.png")
