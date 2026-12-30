// Reads ProbeGi.slang and SkyLight.slang.

// Where the probes end the light of the sky takes over. A point outside every grid gets nothing here, as reflection
// probes know its light better.
GiLight SampleGiLightUnderSky(GpuSceneGlobals Globals, float3 P, float3 N, float3 Reflected, float3 V) {
    GiLight Light = SampleGiLight(Globals, P, N, Reflected, GiViewer(V, length(P), float3(0.0, 0.0, 0.0)));
    if (Light.IsInGrid() && Light.OutsideShare > 0.0) {
        Light.Irradiance += SampleSkyIrradiance(Globals, N) * Light.OutsideShare;
        Light.ReflectedLuminance += Luminance(SampleSkyIrradiance(Globals, Reflected)) * Light.OutsideShare;
    }
    return Light;
}
