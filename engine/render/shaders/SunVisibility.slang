import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

static const uint SceneRayMask = RayMaskShadowCaster;

[[vk::push_constant]] ConstantBuffer<SunVisibilityPushConstants> Push;

#include "ScreenSpace.slang"
#include "SceneRays.slang"
#include "LocalLighting.slang"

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

// Which panel, and where on it: three numbers that move independently of each other.
float3 PanelNoise(uint2 Pixel) {
    const float2 Quad = float2(Pixel >> 1u);
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float3 Offset = float3(InterleavedGradientNoise(Quad + float2(113.0, 71.0)),
                                 InterleavedGradientNoise(Quad.yx + float2(29.0, 151.0)),
                                 InterleavedGradientNoise(Quad + float2(5.0, 211.0)));
    return frac(Offset + (float(Push.NoiseFrame) * 4.0 + InQuad) * float3(0.8191725134, 0.6710436067, 0.5497004779));
}

float PixelSizeAt(float ViewZ) {
    return 2.0 * HalfExtentAt(ViewZ).y * Push.DepthInverseResolution.y;
}

// Clears the surface the ray leaves. Far away the depth image is coarser than the fixed part.
float RayStartOffsetM(float ViewZ) {
    const float DepthStepM = (Push.Orthographic != 0u) ? 0.0 : ViewZ * ViewZ / Push.NearPlane * 6.0e-8;
    return 0.005 + 4.0 * DepthStepM;
}

struct TracedLight {
    float Open;
    float PenumbraM;
};

// One panel stands for all of them, picked by the share of the light it would bring without shadows.
TracedLight TracePanels(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 Origin, float3 N,
                        float Pick, float2 Point) {
    TracedLight Result;
    Result.Open = 1.0;
    Result.PenumbraM = 0.0;
    const uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    float Sum = 0.0;
    float Rest = Pick;
    uint Picked = InvalidBindlessIndex;
    for (uint Item = OffsetCount.x + OffsetCount.y; Item > OffsetCount.x; --Item) {
        const uint Index = LoadClusterLightIndex(Globals, Item - 1u);
        if (Index < Globals.FirstRectLight) {
            break;
        }
        const GpuLocalLight Light = LoadLocalLight(Globals, Index);
        const float Window = EvaluateRangeWindow(Light, P);
        if (Window <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, N)) {
            continue;
        }
        const float Weight = Window * dot(Light.RadianceAndType.rgb, float3(0.2126, 0.7152, 0.0722)) *
                             (length(RectVectorIrradiance(Light, P)) + 1e-6);
        Sum += Weight;
        const float Share = Weight / max(Sum, 1e-20);
        if (Rest < Share) {
            Picked = Index;
            Rest /= Share;
        } else {
            Rest = (Rest - Share) / max(1.0 - Share, 1e-6);
        }
    }
    if (Picked == InvalidBindlessIndex) {
        return Result;
    }
    const GpuLocalLight Light = LoadLocalLight(Globals, Picked);
    if (SelectLocalShadowTile(Light, P, Globals.LocalShadowCount) == 0xFFFFFFFFu) {
        return Result;
    }
    const float2 Size = Light.RectSizeAndSource.xy;
    const float3 Right = Light.CookieRightAndTexture.xyz;
    const float3 Up = cross(Right, Light.DirectionAndCosOuter.xyz);
    const float3 Way = Light.PositionAndRange.xyz + Right * ((Point.x * 2.0 - 1.0) * Size.x) +
                       Up * ((Point.y * 2.0 - 1.0) * Size.y) - Origin;
    const float Distance = length(Way);
    const Optional<float> Blocker =
        TraceBlocker(Globals, Origin, Way / Distance, Distance - 0.01, RayMaskLocalShadowCaster);
    if (Blocker.hasValue) {
        Result.Open = 0.0;
        Result.PenumbraM = 2.0 * max(Size.x, Size.y) * Blocker.value / max(Distance - Blocker.value, 0.01);
    }
    return Result;
}

// Where the penumbra is wider than the quad, its four rays are four samples of the same edge.
float2 ShareInQuad(TracedLight Light, float ViewZ) {
    const float QuadM = 2.0 * PixelSizeAt(ViewZ);
    const float QuadOpen = 0.25 * (Light.Open + QuadReadAcrossX(Light.Open) + QuadReadAcrossY(Light.Open) +
                                   QuadReadAcrossDiagonal(Light.Open));
    const float WidestM = max(max(Light.PenumbraM, QuadReadAcrossX(Light.PenumbraM)),
                              max(QuadReadAcrossY(Light.PenumbraM), QuadReadAcrossDiagonal(Light.PenumbraM)));
    return float2(lerp(Light.Open, QuadOpen, saturate(WidestM / max(QuadM, 1e-6) - 1.0)),
                  saturate(Light.PenumbraM / (max(PixelSizeAt(ViewZ), 1e-6) * StoredPenumbraPixels)));
}

// Red: whether a ray to a random point of the sun arrives. Green: how wide the penumbra is here, 0 where it arrives.
[shader("fragment")]
float4 TraceMain(FullscreenOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    const float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float Open = 1.0;
    float PenumbraM = 0.0;
    TracedLight Panels;
    Panels.Open = 1.0;
    Panels.PenumbraM = 0.0;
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
        if (dot(N, L) > 0.0 && Globals.SunDirectionAndIntensity.w > 0.0) {
            BlockerDistance = TraceBlocker(Globals, Origin, Direction, RayLengthM, SceneRayMask);
        }
        if (BlockerDistance.hasValue) {
            Open = 0.0;
            PenumbraM = 2.0 * SunHalfAngleTangent * BlockerDistance.value;
        }
        if (Globals.FirstRectLight < Globals.LocalLightCount) {
            const float3 Way = CameraRelativeFromViewPosition(Globals, P);
            const float3 Panel = PanelNoise(Pixel);
            Panels = TracePanels(Globals, Input.Position.xy, Way, Origin, N, Panel.x, Panel.yz);
        }
    }
    TracedLight Sun;
    Sun.Open = Open;
    Sun.PenumbraM = PenumbraM;
    return float4(ShareInQuad(Sun, P.z), ShareInQuad(Panels, P.z));
}

float4 LoadTraced(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0);
}

// The taps lie on the surface, so that a slanted one is filtered as wide as its penumbra looks there.
float2 FilterOnSurface(float2 Uv, float2 Center, float2 RadiusPixels, float Turn) {
    const float3 P = LoadViewPosition(Uv);
    const float3 N = ReconstructViewNormal(Uv, P, Push.DepthInverseResolution);
    const float3 Side = normalize(cross(N, abs(N.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0)));
    const float3 Up = cross(N, Side);
    float2 Filtered = Center;
    for (uint Channel = 0u; Channel < 2u; ++Channel) {
        if (RadiusPixels[Channel] <= 0.5) {
            continue;
        }
        const float RadiusM = RadiusPixels[Channel] * PixelSizeAt(P.z);
        float Sum = Center[Channel];
        float WeightSum = 1.0;
        for (int Tap = 0; Tap < FilterTaps; ++Tap) {
            const float R = sqrt((float(Tap) + 0.5) / float(FilterTaps)) * RadiusM;
            const float Angle = Turn + float(Tap) * 2.3999632297;
            const float2 OnScreen = UvFromViewPosition(P + (Side * cos(Angle) + Up * sin(Angle)) * R);
            const float2 TapUv = (floor(OnScreen / Push.DepthInverseResolution) + 0.5) * Push.DepthInverseResolution;
            const float OffPlaneM = abs(dot(LoadViewPosition(TapUv) - P, N));
            const float Weight = saturate(1.0 - OffPlaneM / (0.01 + 0.003 * P.z));
            Sum += LoadTraced(TapUv)[Channel * 2u] * Weight;
            WeightSum += Weight;
        }
        Filtered[Channel] = Sum / WeightSum;
    }
    return Filtered;
}

// Averages the rays of the neighbours over a part of the penumbra. Away from one, nothing changes.
[shader("fragment")]
float2 FilterMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float4 Center = LoadTraced(Uv);
    const float Turn = SunNoise(Pixel).x * 2.0 * Pi;
    float2 Lowest = Center.rb;
    float2 Highest = Center.rb;
    float2 PenumbraSum = Center.ga;
    float2 BlockedCount = select(Center.ga > 0.0, float2(1.0), float2(0.0));
    for (int Tap = 0; Tap < SearchTaps; ++Tap) {
        const float Angle = Turn + float(Tap) * (2.0 * Pi / float(SearchTaps));
        const float Reach = ((Tap & 1) != 0) ? 6.0 : 2.5;
        const float4 Traced = LoadTraced(Uv + float2(cos(Angle), sin(Angle)) * Reach * Push.DepthInverseResolution);
        Lowest = min(Lowest, Traced.rb);
        Highest = max(Highest, Traced.rb);
        PenumbraSum += Traced.ga;
        BlockedCount += select(Traced.ga > 0.0, float2(1.0), float2(0.0));
    }
    const float2 PenumbraPixels = PenumbraSum / max(BlockedCount, 1.0) * StoredPenumbraPixels;
    const float2 WantedRadiusPixels = min(PenumbraPixels * FilterShareOfPenumbra, FilterMaxRadiusPixels);
    const float2 RadiusPixels = select(Highest > Lowest, WantedRadiusPixels, float2(0.0));
    if (all(RadiusPixels <= 0.5) || SampleDeviceDepth(Uv) >= 1.0) {
        return Center.rb;
    }
    return FilterOnSurface(Uv, Center.rb, RadiusPixels, Turn);
}
