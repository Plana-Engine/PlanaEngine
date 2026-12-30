// Reads the light of the probes for each visible surface, so that the surface shader does not have to.
import Fullscreen;
import PbrCommon;
import SceneBindings;

struct GiLookupBindings {
    SamplerState NearestClamp;
    Texture2D NormalRoughness;
    Texture2D Depth;
};
[[vk::binding(0, 3)]] ParameterBlock<GiLookupBindings> Pass;

[[vk::push_constant]] ConstantBuffer<GiLookupPushConstants> Push;

#include "ScreenSpace.slang"
#include "ProbeGi.slang"
#include "SkyLight.slang"
#include "GiUnderSky.slang"

// The alpha holds GiLight::ReflectedLuminance, which is above 0 inside a volume and 0 outside every one.
[shader("fragment")]
float4 LookupMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.Screen.InverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const GpuSceneGlobals Globals = Scene.Globals[0];
    const float3 PView = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    const float3 P = CameraRelativeFromScreenView(Globals, PView);
    const float3 V = CameraRelativeFromScreenView(Globals, TowardEye(PView));
    const PrepassSurface Surface = PrepassSurface.Unpack(
        Pass.NormalRoughness.SampleLevel(Pass.NearestClamp, Uv, 0.0));
    const float3 N = normalize(Surface.Normal);
    const GiLight Light = SampleGiLightUnderSky(Globals, P, N, reflect(-V, N), V);
    return float4(Light.Irradiance, Light.IsInGrid() ? max(Light.ReflectedLuminance, 1e-4) : 0.0);
}
