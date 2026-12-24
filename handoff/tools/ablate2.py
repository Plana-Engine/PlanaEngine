import sys; sys.path.insert(0,"scratch"); from ablate import run,P
L="LocalLighting.slang"; C="PbrCommon.slang"
GI=("BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity)","(Irradiance * IblIntensity)")
g={P:[GI]}
run("no gi",g)
SHD="float EvaluateLocalShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN,\n                          uint ReceiverCharacter = NoCharacter) {\n"
def v(n,e): run("no gi, "+n,{**g,**e})
v("no local shadow",{L:[(SHD,SHD+"    if (true) return 1.0;\n")]})
v("no cookie/ies",{L:[("OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);","")]})
v("no rects",{L:[("return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item);","return Sum;")]})
v("no sourced",{L:[("    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,\n                                               EndItem, Item);\n","")]})
v("only plain",{L:[("    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,\n                                               EndItem, Item);\n",""),("return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item);","return Sum;")]})
v("only plain, no shadow",{L:[("    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,\n                                               EndItem, Item);\n",""),("return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item);","return Sum;"),(SHD,SHD+"    if (true) return 1.0;\n")]})
v("no clearcoat",{P:[GI,("Surface.ClearcoatFactor = Material.GetClearcoatFactor();","Surface.ClearcoatFactor = 0.0;")]})
