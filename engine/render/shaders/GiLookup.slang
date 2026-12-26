// REFERENCE PICTURES ONLY, not for a pull request: the indirect light of every pixel from many rays instead of the probes.
import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskStatic | RayMaskLightSource;

[[vk::push_constant]] ConstantBuffer<GiLookupPushConstants> Push;

#include "ScreenSpace.slang"
#include "ProbeGi.slang"
#include "LocalLighting.slang"
#include "RayHitShading.slang"

static const uint RaysPerPixel = 32u;

uint HashStep(inout uint State) {
    State = State * 747796405u + 2891336453u;
    const uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    return (Word >> 22u) ^ Word;
}

float NextRandom(inout uint State) {
    return float(HashStep(State) >> 8u) / 16777216.0;
}

float3 GatherIrradiance(GpuSceneGlobals Globals, uint2 Pixel, float3 P, float3 N) {
    uint State = Pixel.x * 1973u + Pixel.y * 9277u +
                 (asuint(Globals.CameraRelativeViewProj[0][2]) ^ asuint(Globals.CameraRelativeViewProj[1][2]));
    HashStep(State);
    const float3 Side = normalize(cross(N, abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float3 Across = cross(N, Side);
    const float3 Origin = P + N * (0.005 + 0.0005 * length(P));
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint RayIndex = 0u; RayIndex < RaysPerPixel; ++RayIndex) {
        const float U = NextRandom(State);
        const float Angle = 2.0 * Pi * NextRandom(State);
        const float Radius = sqrt(U);
        RayDesc Ray;
        Ray.Origin = Origin;
        Ray.Direction = normalize(Side * (Radius * cos(Angle)) + Across * (Radius * sin(Angle)) + N * sqrt(1.0 - U));
        Ray.TMin = 0.0;
        Ray.TMax = GiMissDistance;
        RayQuery<RAY_FLAG_NONE> Query;
        TraceScene(Globals, Ray, SceneRayMask, Query);
        if (Query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
            Sum += SampleSkyRadiance(Globals, Ray.Direction);
            continue;
        }
        bool BackFace;
        const float3 Radiance = ShadeHit(Globals, Ray.Direction, Query.CommittedRayT(), 3.0,
                                         Query.CommittedInstanceID() + Query.CommittedGeometryIndex(),
                                         Query.CommittedPrimitiveIndex(), Query.CommittedTriangleBarycentrics(), 0.0,
                                         BackFace);
        Sum += BackFace ? float3(0.0, 0.0, 0.0) : Radiance;
    }
    return Sum / float(RaysPerPixel);
}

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
    const float3 PView = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    const float3 P = CameraRelativeFromViewPosition(Globals, PView);
    const float3 V = CameraRelativeFromViewPosition(Globals, TowardEye(PView));
    const float3 N =
        normalize(BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0).xyz);
    const GiLight Light = SampleGiLight(Globals, P, N, reflect(-V, N), V, length(P));
    const float3 Irradiance = Light.InVolume ? GatherIrradiance(Globals, Pixel, P, N) : Light.Irradiance;
    return float4(Irradiance, Light.InVolume ? max(Light.ReflectedLuminance, 1e-4) : 0.0);
}
