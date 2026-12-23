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

[[vk::push_constant]] ConstantBuffer<SunVisibilityPushConstants> Push;

#include "ScreenSpace.slang"
#include "SceneRays.slang"
#include "LocalLighting.slang"
#include "PenumbraFilter.slang"

// The share of the light of all panels that is blocked, by colour channel: once for what a surface scatters, once for
// its highlights.
struct BlockedPanels {
    float4 DiffuseAndPenumbra : SV_Target0;
    float4 Specular : SV_Target1;
};

struct PanelRatios {
    float4 Diffuse : SV_Target0;
    float4 Specular : SV_Target1;
};

// Two numbers for each panel that move independently of each other.
float2 PanelNoise(uint2 Pixel, uint Panel) {
    const float2 Quad = float2(Pixel >> 1u) + float2(5.0, 11.0) * float(Panel);
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float2 Offset = float2(InterleavedGradientNoise(Quad.yx + float2(29.0, 151.0)),
                                 InterleavedGradientNoise(Quad + float2(5.0, 211.0)));
    return frac(Offset + (float(Push.NoiseFrame) * 4.0 + InQuad) * float2(0.7548776662, 0.5698402910));
}

struct PanelShare {
    uint Light;
    float3 Diffuse;
    float3 Specular;
};

static const uint MostPanels = 8u;
// A panel that brings less than this of every colour channel gets no ray.
static const float LeastShare = 0.02;

struct Blocked {
    bool Any;
    float PenumbraM;
};

Blocked TracePanel(GpuSceneGlobals Globals, GpuLocalLight Light, float3 Origin, float2 Point) {
    Blocked Result;
    const float2 Size = Light.RectSizeAndSource.xy;
    const float3 Right = Light.CookieRightAndTexture.xyz;
    const float3 Up = cross(Right, Light.DirectionAndCosOuter.xyz);
    const float3 Way = Light.PositionAndRange.xyz + Right * ((Point.x * 2.0 - 1.0) * Size.x) +
                       Up * ((Point.y * 2.0 - 1.0) * Size.y) - Origin;
    const float Distance = length(Way);
    const Optional<float> Blocker =
        TraceBlocker(Globals, Origin, Way / Distance, Distance - 0.01, RayMaskLocalShadowCaster);
    Result.Any = Blocker.hasValue;
    Result.PenumbraM =
        Blocker.hasValue ? 2.0 * max(Size.x, Size.y) * Blocker.value / max(Distance - Blocker.value, 0.01) : 0.0;
    return Result;
}

BlockedPanels TracePanels(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 Origin, float3 V,
                          float3 N, float Roughness) {
    PanelShare Panels[MostPanels];
    uint Count = 0u;
    float3 DiffuseSum = 1e-12;
    float3 SpecularSum = 1e-12;
    const uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    const float3x3 Frame = MakeViewFrame(N, V);
    const SpecularLobes Lobes = LoadSpecularLobes(Globals.AreaLightTableBindless, saturate(dot(N, V)), Roughness);
    const float3x3 SpecularFrame = mul(Lobes.F0ToCosine, Frame);
    for (uint Item = OffsetCount.x + OffsetCount.y; Item > OffsetCount.x; --Item) {
        const uint Index = LoadClusterLightIndex(Globals, Item - 1u);
        if (Index < Globals.FirstRectLight || Count == MostPanels) {
            break;
        }
        const GpuLocalLight Light = LoadLocalLight(Globals, Index);
        const float Window = EvaluateRangeWindow(Light, P);
        if (Window <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, N)) {
            continue;
        }
        const RectCorners Corners = CornersFrom(Light, P);
        const float3 Radiance = Light.RadianceAndType.rgb * Window;
        PanelShare Panel;
        Panel.Light = Index;
        Panel.Diffuse = Radiance * CoveredCosine(Corners, Frame);
        Panel.Specular = Radiance * (Lobes.Energy.x * CoveredCosine(Corners, SpecularFrame));
        DiffuseSum += Panel.Diffuse;
        SpecularSum += Panel.Specular;
        Panels[Count++] = Panel;
    }
    BlockedPanels Result;
    Result.DiffuseAndPenumbra = 0.0;
    Result.Specular = 0.0;
    float WeightSum = 0.0;
    for (uint Item = 0u; Item < Count; ++Item) {
        const float3 Diffuse = Panels[Item].Diffuse / DiffuseSum;
        const float3 Specular = Panels[Item].Specular / SpecularSum;
        const float3 Most = max(Diffuse, Specular);
        const float Weight = max(Most.r, max(Most.g, Most.b));
        const GpuLocalLight Light = LoadLocalLight(Globals, Panels[Item].Light);
        if (Weight < LeastShare || SelectLocalShadowTile(Light, P, Globals.LocalShadowCount) == 0xFFFFFFFFu) {
            continue;
        }
        const Blocked Panel = TracePanel(Globals, Light, Origin, PanelNoise(uint2(FragmentCoordinate), Item));
        if (Panel.Any) {
            Result.DiffuseAndPenumbra += float4(Diffuse, Panel.PenumbraM * Weight);
            Result.Specular.rgb += Specular;
            WeightSum += Weight;
        }
    }
    Result.DiffuseAndPenumbra.a /= max(WeightSum, 1e-6);
    return Result;
}

float4 ShareInQuad(float4 Value, float Share) {
    const float4 Mean =
        0.25 * (Value + QuadReadAcrossX(Value) + QuadReadAcrossY(Value) + QuadReadAcrossDiagonal(Value));
    return lerp(Value, Mean, Share);
}

[shader("fragment")]
BlockedPanels TraceMain(FullscreenOutput Input) {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    const float3 ViewP = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    BlockedPanels Result;
    Result.DiffuseAndPenumbra = 0.0;
    Result.Specular = 0.0;
    if (DeviceDepth < 1.0) {
        const float3 GeomN =
            CameraRelativeFromViewPosition(Globals, ReconstructViewNormal(Uv, ViewP, Push.DepthInverseResolution));
        const float3 P = CameraRelativeFromViewPosition(Globals, ViewP);
        float4 Surface =
            BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0);
        Surface.a = abs(Surface.a);
        if (Surface.a >= LightSourceRoughnessOffset) {
            Surface.a -= LightSourceRoughnessOffset;
        }
        Result = TracePanels(Globals, Input.Position.xy, P, P + GeomN * RayStartOffsetM(ViewP.z),
                             CameraRelativeFromViewPosition(Globals, TowardEye(ViewP)), normalize(Surface.xyz),
                             Surface.a);
    }
    // Where the penumbra is wider than the quad, its four rays are four samples of the same edge.
    const float PenumbraM = Result.DiffuseAndPenumbra.a;
    const float WidestM = max(max(PenumbraM, QuadReadAcrossX(PenumbraM)),
                              max(QuadReadAcrossY(PenumbraM), QuadReadAcrossDiagonal(PenumbraM)));
    const float Share = saturate(WidestM / max(2.0 * PixelSizeAt(ViewP.z), 1e-6) - 1.0);
    Result.DiffuseAndPenumbra.rgb = ShareInQuad(Result.DiffuseAndPenumbra, Share).rgb;
    Result.DiffuseAndPenumbra.a = saturate(PenumbraM / (max(PixelSizeAt(ViewP.z), 1e-6) * StoredPenumbraPixels));
    Result.Specular = ShareInQuad(Result.Specular, Share);
    return Result;
}

float4 LoadDiffuse(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0);
}

float3 LoadSpecular(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SpecularBindless)].SampleLevel(Uv, 0.0).rgb;
}

[shader("fragment")]
PanelRatios FilterMain(FullscreenOutput Input) {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float4 Center = LoadDiffuse(Uv);
    float3 Diffuse = Center.rgb;
    float3 Specular = LoadSpecular(Uv);
    const float Turn = InterleavedGradientNoise(float2(Pixel) + 5.588238 * float(Push.NoiseFrame)) * 2.0 * Pi;
    float3 Lowest = Diffuse;
    float3 Highest = Diffuse;
    float PenumbraSum = Center.a;
    float BlockedCount = (Center.a > 0.0) ? 1.0 : 0.0;
    for (int Tap = 0; Tap < SearchTaps; ++Tap) {
        const float Angle = Turn + float(Tap) * (2.0 * Pi / float(SearchTaps));
        const float Reach = ((Tap & 1) != 0) ? 6.0 : 2.5;
        const float4 Traced = LoadDiffuse(Uv + float2(cos(Angle), sin(Angle)) * Reach * Push.DepthInverseResolution);
        Lowest = min(Lowest, Traced.rgb);
        Highest = max(Highest, Traced.rgb);
        PenumbraSum += Traced.a;
        BlockedCount += (Traced.a > 0.0) ? 1.0 : 0.0;
    }
    const float RadiusPixels = min(PenumbraSum / max(BlockedCount, 1.0) * StoredPenumbraPixels * FilterShareOfPenumbra,
                                   FilterMaxRadiusPixels);
    if (any(Highest - Lowest > 0.02) && RadiusPixels > 0.5 && SampleDeviceDepth(Uv) < 1.0) {
        const SurfaceTaps Taps = MakeSurfaceTaps(Uv, RadiusPixels, Turn);
        float WeightSum = 1.0;
        for (int Tap = 0; Tap < FilterTaps; ++Tap) {
            const float3 UvAndWeight = Taps.Get(Tap);
            Diffuse += LoadDiffuse(UvAndWeight.xy).rgb * UvAndWeight.z;
            Specular += LoadSpecular(UvAndWeight.xy) * UvAndWeight.z;
            WeightSum += UvAndWeight.z;
        }
        Diffuse /= WeightSum;
        Specular /= WeightSum;
    }
    PanelRatios Result;
    Result.Diffuse = float4(1.0 - Diffuse, 1.0);
    Result.Specular = float4(1.0 - Specular, 1.0);
    return Result;
}
