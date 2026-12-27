import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskShadowCaster;

[[vk::push_constant]] ConstantBuffer<SunVisibilityPushConstants> Push;

#include "ScreenSpace.slang"
#include "SceneRays.slang"

static const float RayLengthM = 1.0e4;
// The sun and the moon are both about 0.53 degrees wide.
static const float SunHalfAngleTangent = 0.004625;
float4 LoadTraced(float2 Uv) {
    const float2 Traced = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0).rg;
    return float4(Traced.rrr, Traced.g);
}

#include "PenumbraFilter.slang"

// The four pixels of a quad take points far apart, and so do the frames TAA blends.
float2 SunNoise(uint2 Pixel) {
    const float2 Quad = float2(Pixel >> 1u);
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float2 Offset =
        float2(InterleavedGradientNoise(Quad), InterleavedGradientNoise(Quad + float2(47.0, 17.0)));
    return frac(Offset + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910) +
                InQuad * float2(0.25, 0.3819660113));
}

// Red: whether a ray to a random point of the sun arrives. Green: how wide the penumbra is here, 0 where it arrives.
[shader("fragment")]
float2 TraceMain(FullscreenOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    const float3 P = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float Open = 1.0;
    float PenumbraM = 0.0;
    if (DeviceDepth < 1.0) {
        const float3 ViewN = ReconstructScreenViewNormal(Uv, P, Push.DepthInverseResolution);
        const float3 N = CameraRelativeFromScreenView(Globals, ViewN);
        const float3 Origin = CameraRelativeFromScreenView(Globals, P) + N * RayStartOffsetM(P.z);
        const float3 L = normalize(Globals.DirectionToSunAndIntensity.xyz);
        const float3 Side = normalize(cross(L, abs(L.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
        const float2 Noise = SunNoise(Pixel);
        const float Radius = sqrt(Noise.x) * SunHalfAngleTangent;
        const float Angle = Noise.y * 2.0 * Pi;
        const float3 Direction = normalize(L + (Side * cos(Angle) + cross(L, Side) * sin(Angle)) * Radius);
        Optional<float> BlockerDistance = 0.0;
        if (dot(N, L) > 0.0) {
            BlockerDistance = TraceBlocker(Globals, Origin, Direction, RayLengthM, SceneRayMask);
        }
        if (BlockerDistance.hasValue) {
            Open = 0.0;
            PenumbraM = 2.0 * SunHalfAngleTangent * BlockerDistance.value;
        }
    }
    return float2(ShareInQuad(float3(Open, Open, Open), QuadShare(PenumbraM, P.z)).r, StorePenumbra(PenumbraM, P.z));
}

// Averages the rays of the neighbours over a part of the penumbra. Away from one, nothing changes.
[shader("fragment")]
float FilterMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float4 Center = LoadTraced(Uv);
    const float Turn = SunNoise(Pixel).x * 2.0 * Pi;
    const float RadiusPixels = FindFilterRadiusPixels(Uv, Center, Turn, 0.0);
    if (RadiusPixels <= 0.0) {
        return Center.r;
    }
    const SurfaceTaps Taps = MakeSurfaceTaps(Uv, RadiusPixels, Turn);
    float Sum = Center.r;
    float WeightSum = 1.0;
    for (int Tap = 0; Tap < FilterTaps; ++Tap) {
        const float3 UvAndWeight = Taps.Get(Tap);
        Sum += LoadTraced(UvAndWeight.xy).r * UvAndWeight.z;
        WeightSum += UvAndWeight.z;
    }
    return Sum / WeightSum;
}
