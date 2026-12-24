// Reads the light of the probes for each visible surface, so that the surface shader does not have to.
import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];

[[vk::push_constant]] ConstantBuffer<GiLookupPushConstants> Push;

#include "ScreenSpace.slang"
#include "ProbeGi.slang"

[shader("fragment")]
float4 LookupMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const float3 PView = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    const float3 P = CameraRelativeFromViewPosition(Globals, PView);
    const float3 V = CameraRelativeFromViewPosition(Globals, TowardEye(PView));
    const float3 N =
        normalize(BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0).xyz);
    bool InVolume;
    const float3 Irradiance = SampleGiIrradiance(Globals, P, N, V, length(P), InVolume);
    return float4(Irradiance, InVolume ? 1.0 : 0.0);
}
