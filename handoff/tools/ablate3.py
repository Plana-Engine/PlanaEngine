import sys; sys.path.insert(0,"scratch"); from ablate import run,P
L="LocalLighting.slang"; A="AreaLights.slang"; G="ProbeGi.slang"
LL=("if (Globals.LocalLightCount > 0u) {\n            FinalHdr +=\n","if (false) {\n            FinalHdr +=\n")
GI=("BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity)","(Irradiance * IblIntensity)")
g={P:[LL]}
run("no local (gi peak)",g)
# GI first, before shadow/probes
early=[("        float Shadow =\n            (dot(N, L) > 0.0)","        float GiCoverage;\n        const float3 GiIrradianceEarly = SampleGiIrradiance(Globals, Input.CameraRelativePosition, N, V, GiCoverage);\n        float Shadow =\n            (dot(N, L) > 0.0)"),
 ("BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity)","(GiIrradianceEarly + Irradiance * IblIntensity * (1.0 - GiCoverage))")]
run("no local, gi early",{P:[LL]+early})
run("no local, gi [loop] corner",{P:[LL],G:[("    for (uint Corner = 0u; Corner < 8u","    [loop]\n    for (uint Corner = 0u; Corner < 8u")]})
run("no local, gi no dist",{P:[LL],G:[("SampleGiProbeDistance(Globals, Volume, Probe, FromProbe / max(Distance, 1e-4))","float2(1e3,1e6)")]})
run("no local, gi 1 corner",{P:[LL],G:[("Corner < 8u","Corner < 1u")]})
n={P:[GI]}
run("no gi (rect peak)",n)
C=lambda e:{P:[GI],A:e}
run("rect: no clip",C([("    if (all(Heights > 0.0)) {","    if (true) {")]))
run("rect: diffuse only",C([(" +\n                  CoveredSpecular(TableBindless, Corners, Frame, Surface.NdotV, Surface.Roughness, Surface.F0,\n                                  Surface.F90) *\n                      (Surface.EnergyCompensation * Surface.HighlightShare)","")]))
run("rect: no coat",C([("if (Surface.ClearcoatFactor > 0.0) {","if (false) {")]))
run("rect: no leave out",{P:[GI],L:[("        LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);\n        Sum += EvaluateRectLightPbr","        Sum += EvaluateRectLightPbr")]})
run("rect: no shadow",{P:[GI],L:[("        Reach *= EvaluateLocalShadow(Globals, Light, P, GeomN);\n","")]})
