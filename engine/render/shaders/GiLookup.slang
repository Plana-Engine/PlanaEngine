// Reads the light of the probes for each visible surface, so that the surface shader does not have to.
import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];

[[vk::push_constant]] ConstantBuffer<GiLookupPushConstants> Push;

#include "ScreenSpace.slang"
#include "ProbeGi.slang"

// The alpha holds GiLight::ReflectedLuminance, which is above 0 inside a volume and 0 outside every one.
[shader("fragment")]
float4 LookupMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const float3 PView = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    const float3 P = CameraRelativeFromScreenView(Globals, PView);
    const float3 V = CameraRelativeFromScreenView(Globals, TowardEye(PView));
    const PrepassSurface Surface = PrepassSurface.Unpack(
        BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0));
    const float3 N = normalize(Surface.Normal);
    const GiLight Light = SampleGiLight(Globals, P, N, reflect(-V, N), V, length(P));
    return float4(Light.Irradiance, Light.InVolume ? max(Light.ReflectedLuminance, 1e-4) : 0.0);
}
