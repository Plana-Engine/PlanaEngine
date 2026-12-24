src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
o=keep["LocalLighting.slang"]; a=o[o.index("// Adds the lights of a cluster from slot Item up"):o.index("float3 EvaluateRectLightsPbr(")]
b='''float3 EvaluatePointOrSpotLightPbr<let HasSource : bool>(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P,
                                                         float3 GeomN, PbrSurface ReceivingSurface,
                                                         float ReflectedShare) {
    float3 L;
    float3 Radiance;
    if (!EvaluatePointOrSpotLight(Light, P, L, Radiance) || dot(ReceivingSurface.N, L) <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
    PbrSurface Surface = ReceivingSurface;
    if (HasSource) {
        LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);
    }
    return EvaluatePbrDirectLight(Surface, L, Radiance);
}

// Adds the lights of a cluster from slot Item up to the light EndLight, and leaves Item at the first one after them.
float3 EvaluatePointAndSpotLightsPbr<let HasSource : bool>(GpuSceneGlobals Globals, float3 P, float3 GeomN,
                                                           PbrSurface Surface, float ReflectedShare, uint EndLight,
                                                           uint EndItem, inout uint Item) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    while (Item < EndItem) {
        const uint LightIndex = LoadClusterLightIndex(Globals, Item);
        if (LightIndex >= EndLight) {
            break;
        }
        Sum += EvaluatePointOrSpotLightPbr<HasSource>(Globals, LoadLocalLight(Globals, LightIndex), P, GeomN, Surface,
                                                      ReflectedShare);
        ++Item;
    }
    return Sum;
}

'''
go("func","LocalLighting.slang",a,b)
open("scratch/LL_func.slang","w",encoding="utf8",newline="\n").write(o.replace(a,b))
# which light the lines come from: only loop 1, only loop 2
S="    return Sum + EvaluateRectLightsPbr("
m=o[o.index("    float3 Sum = EvaluatePointAndSpotLightsPbr<false>"):o.index(S)]
go("loop1","LocalLighting.slang",S,"    return Sum - Sum2 + EvaluateRectLightsPbr(") if False else None
go("loop2x","LocalLighting.slang","    Sum += EvaluatePointAndSpotLightsPbr<true>","    Sum *= 0.0;\n    Sum += EvaluatePointAndSpotLightsPbr<true>")
go("loop1x","LocalLighting.slang","    Sum += EvaluatePointAndSpotLightsPbr<true>","    Sum += 0.0 * EvaluatePointAndSpotLightsPbr<true>")
L=("func","loop2x","loop1x"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm8.png")
