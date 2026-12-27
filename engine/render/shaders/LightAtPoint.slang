// The light on something small that hangs in the air: a sprite, a drop, a flake.
#include "SkyLight.slang"

// The local lights whose cluster P is in; none for a point behind the camera.
uint2 LocalLightsNear(GpuSceneGlobals Globals, float3 P) {
    if (Globals.LocalLightCount == 0u) {
        return uint2(0u, 0u);
    }
    float4 Clip = mul(Globals.CameraRelativeViewProj, float4(P, 1.0));
    if (Clip.w <= 1e-4) {
        return uint2(0u, 0u);
    }
    float2 Ndc = Clip.xy / Clip.w;
    float2 Pixel = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5) * Globals.ViewportSizeAndInverse.xy;
    return LoadLocalLightCluster(Globals, Pixel, P);
}

float3 LightAtPoint(GpuSceneGlobals Globals, float3 P) {
    float3 SunIrradiance = Globals.SunColorAndIblIntensity.rgb * Globals.DirectionToSunAndIntensity.w;
    float3 Light = SunIrradiance * SampleSunShadowAtPoint(Globals, P);
    uint2 OffsetCount = LocalLightsNear(Globals, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight Local = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        float3 L;
        float3 Irradiance;
        if (EvaluateLocalLight(Local, P, L, Irradiance)) {
            Light += Irradiance * SampleLocalShadowAtPoint(Globals, Local, P);
        }
    }
    return Light * (0.5 / Pi) + SampleSkyIrradiance(Globals, float3(0.0, 1.0, 0.0));
}
