import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskShadowCaster;

[[vk::push_constant]] ConstantBuffer<SunVisibilityPushConstants> Push;

#include "ScreenSpace.slang"
#include "SceneRays.slang"

static const float RayLengthM = 1.0e4;
// The sun and the moon are both about 0.53 degrees wide.
static const float SunHalfAngleTangent = 0.004625;
static const float StoredPenumbraPixels = 64.0;

static const float FilterShareOfPenumbra = 0.3;
static const float FilterMaxRadiusPixels = 12.0;
static const int FilterTaps = 8;
static const int SearchTaps = 6;

// The four pixels of a quad take points far apart, and so do the frames TAA blends.
float2 SunNoise(uint2 Pixel) {
    const float2 Quad = float2(Pixel >> 1u);
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float2 Offset =
        float2(InterleavedGradientNoise(Quad), InterleavedGradientNoise(Quad + float2(47.0, 17.0)));
    return frac(Offset + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910) +
                InQuad * float2(0.25, 0.3819660113));
}

float PixelSizeAt(float ViewZ) {
    return 2.0 * HalfExtentAt(ViewZ).y * Push.DepthInverseResolution.y;
}

// Clears the surface the ray leaves. Far away the depth image is coarser than the fixed part.
float RayStartOffsetM(float ViewZ) {
    const float DepthStepM = (Push.Orthographic != 0u) ? 0.0 : ViewZ * ViewZ / Push.NearPlane * 6.0e-8;
    return 0.005 + 4.0 * DepthStepM;
}

// Red: whether a ray to a random point of the sun arrives. Green: how wide the penumbra is here, 0 where it arrives.
[shader("fragment")]
float2 TraceMain(FullscreenOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    const float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float Open = 1.0;
    float PenumbraM = 0.0;
    if (DeviceDepth < 1.0) {
        const float3 ViewN = ReconstructViewNormal(Uv, P, Push.DepthInverseResolution);
        const float3 N = CameraRelativeFromViewPosition(Globals, ViewN);
        const float3 Origin = CameraRelativeFromViewPosition(Globals, P) + N * RayStartOffsetM(P.z);
        const float3 L = normalize(Globals.SunDirectionAndIntensity.xyz);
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
    // Where the penumbra is wider than the quad, its four rays are four samples of the same edge.
    const float QuadM = 2.0 * PixelSizeAt(P.z);
    const float QuadOpen =
        0.25 * (Open + QuadReadAcrossX(Open) + QuadReadAcrossY(Open) + QuadReadAcrossDiagonal(Open));
    const float WidestM = max(max(PenumbraM, QuadReadAcrossX(PenumbraM)),
                              max(QuadReadAcrossY(PenumbraM), QuadReadAcrossDiagonal(PenumbraM)));
    return float2(lerp(Open, QuadOpen, saturate(WidestM / max(QuadM, 1e-6) - 1.0)),
                  saturate(PenumbraM / (max(PixelSizeAt(P.z), 1e-6) * StoredPenumbraPixels)));
}

float2 LoadTraced(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0).rg;
}

// The taps lie on the surface, so that a slanted one is filtered as wide as its penumbra looks there.
float FilterOnSurface(float2 Uv, float Center, float RadiusPixels, float Turn) {
    const float3 P = LoadViewPosition(Uv);
    const float3 N = ReconstructViewNormal(Uv, P, Push.DepthInverseResolution);
    const float3 Side = normalize(cross(N, abs(N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float3 Up = cross(N, Side);
    const float RadiusM = RadiusPixels * PixelSizeAt(P.z);
    float Sum = Center;
    float WeightSum = 1.0;
    for (int Tap = 0; Tap < FilterTaps; ++Tap) {
        const float R = sqrt((float(Tap) + 0.5) / float(FilterTaps)) * RadiusM;
        const float Angle = Turn + float(Tap) * 2.3999632297;
        const float2 OnScreen = UvFromViewPosition(P + (Side * cos(Angle) + Up * sin(Angle)) * R);
        const float2 TapUv = (floor(OnScreen / Push.DepthInverseResolution) + 0.5) * Push.DepthInverseResolution;
        const float OffPlaneM = abs(dot(LoadViewPosition(TapUv) - P, N));
        const float Weight = saturate(1.0 - OffPlaneM / (0.01 + 0.003 * P.z));
        Sum += LoadTraced(TapUv).r * Weight;
        WeightSum += Weight;
    }
    return Sum / WeightSum;
}

// Averages the rays of the neighbours over a part of the penumbra. Away from one, nothing changes.
[shader("fragment")]
float FilterMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float2 Center = LoadTraced(Uv);
    const float Turn = SunNoise(Pixel).x * 2.0 * Pi;
    float Lowest = Center.r;
    float Highest = Center.r;
    float PenumbraSum = Center.g;
    float BlockedCount = (Center.g > 0.0) ? 1.0 : 0.0;
    for (int Tap = 0; Tap < SearchTaps; ++Tap) {
        const float Angle = Turn + float(Tap) * (2.0 * Pi / float(SearchTaps));
        const float RadiusPixels = ((Tap & 1) != 0) ? 6.0 : 2.5;
        const float2 Traced =
            LoadTraced(Uv + float2(cos(Angle), sin(Angle)) * RadiusPixels * Push.DepthInverseResolution);
        Lowest = min(Lowest, Traced.r);
        Highest = max(Highest, Traced.r);
        PenumbraSum += Traced.g;
        BlockedCount += (Traced.g > 0.0) ? 1.0 : 0.0;
    }
    const float PenumbraPixels = PenumbraSum / max(BlockedCount, 1.0) * StoredPenumbraPixels;
    const float RadiusPixels = min(PenumbraPixels * FilterShareOfPenumbra, FilterMaxRadiusPixels);
    if (Highest <= Lowest || RadiusPixels <= 0.5 || SampleDeviceDepth(Uv) >= 1.0) {
        return Center.r;
    }
    return FilterOnSurface(Uv, Center.r, RadiusPixels, Turn);
}
