src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
END="    PbrFragmentOutput Out;\n    Out.HdrColor = float4(max(FinalHdr, float3(0.0, 0.0, 0.0)), BaseColor.a);\n    Out.Velocity = Velocity;"
o=keep["PbrLit.slang"]
bad="any((asuint(%s) & 0x7F800000u) == 0x7F800000u)"
def out(name,e): go(name,"PbrLit.slang",END,"    PbrFragmentOutput Out;\n    Out.HdrColor = float4("+e+", BaseColor.a);\n    Out.Velocity = Velocity;")
out("b_bits","("+bad%"FinalHdr"+" ? float3(1.0, 0.0, 0.0) : max(FinalHdr, float3(0.0)))")
out("b_int","(any(asint(FinalHdr) > asint(0.08)) ? float3(1.0, 0.0, 0.0) : max(FinalHdr, float3(0.0)))")
out("b_vel","(any((asuint(Velocity) & 0x7F800000u) == 0x7F800000u) ? float3(1.0, 0.0, 0.0) : max(FinalHdr, float3(0.0)))")
out("b_alpha","float3(BaseColor.a, 0.0, 0.0) * 0.1")
L=("bits","int","vel","alpha"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_b_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm15.png")
