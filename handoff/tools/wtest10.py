src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
C="FinalHdr = DirectLighting + Ambient + Emissive;\n        const float3 PlanaBefore = FinalHdr;"
END="    PbrFragmentOutput Out;\n    Out.HdrColor = float4(max(FinalHdr, float3(0.0, 0.0, 0.0)), BaseColor.a);\n    Out.Velocity = Velocity;"
o=keep["PbrLit.slang"]; print("count",o.count(END))
def out(name,e): go(name,"PbrLit.slang",END,"    PbrFragmentOutput Out;\n    Out.HdrColor = float4("+e+", BaseColor.a);\n    Out.Velocity = Velocity;")
out("t_nan","(any(isnan(FinalHdr)) ? float3(1.0, 0.0, 0.0) : any(isinf(FinalHdr)) ? float3(0.0, 1.0, 0.0) : any(FinalHdr < 0.0) ? float3(0.0, 0.0, 1.0) : FinalHdr)")
out("t_big","(any(FinalHdr > 0.12) ? float3(1.0, 0.0, 0.0) : FinalHdr)")
L=("nan","big"); c=Image.new("RGB",(1920,540))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_t_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),(i*960,0))
c.save("scratch/worm13.png")
