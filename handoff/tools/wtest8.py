src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
o=keep["LocalLighting.slang"]; S="    return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item);"
T2="    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,\n                                               EndItem, Item);\n"
go("q_norect","LocalLighting.slang",S,"    return Sum;")
go("q_no2","LocalLighting.slang",T2+S,"    return Sum;")
i=o.index("    float3 Sum = EvaluatePointAndSpotLightsPbr<false>"); go("q_one","LocalLighting.slang",o[i:o.index(S)+len(S)],"    float3 Sum = EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,\n                                               EndItem, Item);\n"+S)
go("q_noemis","PbrLit.slang",I,"FinalHdr = DirectLighting + Ambient;")
go("q_nodir","PbrLit.slang",I,"FinalHdr = Ambient + Emissive;")
go("q_nocoat","PbrLit.slang","const bool HasClearcoat = Surface.ClearcoatFactor > 0.0;","const bool HasClearcoat = false;")
L=("norect","no2","one","noemis","nodir","nocoat"); c=Image.new("RGB",(1920,1620))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_q_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm11.png")
