src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
S="    return Sum + EvaluateRectLightsPbr("
go("norect","LocalLighting.slang",S,"    return Sum + 0.0 * EvaluateRectLightsPbr(")
G="        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Item));\n        float Reach"
go("guard","LocalLighting.slang",G,"        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Item));\n        if (!IsRectLocalLight(Light)) { continue; }\n        float Reach")
go("red","LocalLighting.slang",G,"        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Item));\n        if (!IsRectLocalLight(Light)) { Sum += float3(1.0, 0.0, 0.0); continue; }\n        float Reach")
L=("norect","guard","red"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm9.png")
