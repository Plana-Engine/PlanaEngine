import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> GiUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];
[[vk::binding(4, 0)]] RaytracingAccelerationStructure SceneAccelerationStructure;

[[vk::push_constant]] ConstantBuffer<RectLightVisibilityPushConstants> Push;

#include "ScreenSpace.slang"
#include "SceneRays.slang"
#include "LocalLighting.slang"

float4 LoadTraced(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.DiffuseBindless)].SampleLevel(Uv, 0.0);
}

float3 LoadTracedSpecular(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SpecularBindless)].SampleLevel(Uv, 0.0).rgb;
}

#include "PenumbraFilter.slang"

// The share of the light of all rect lights that is blocked, by colour channel: once for what a surface scatters,
// once for its highlights.
struct BlockedRectLights {
    float4 DiffuseAndPenumbra : SV_Target0;
    float4 Specular : SV_Target1;
};

struct RectLightRatios {
    float4 Diffuse : SV_Target0;
    float4 Specular : SV_Target1;
};

// Two numbers for each rect light that move independently of each other.
float2 RectLightNoise(uint2 Pixel, uint RectLight) {
    const float2 Quad = float2(Pixel >> 1u) + float2(5.0, 11.0) * float(RectLight);
    const float InQuad = float((Pixel.x & 1u) + 2u * (Pixel.y & 1u));
    const float2 Offset = float2(InterleavedGradientNoise(Quad.yx + float2(29.0, 151.0)),
                                 InterleavedGradientNoise(Quad + float2(5.0, 211.0)));
    return frac(Offset + (float(Push.NoiseFrame) * 4.0 + InQuad) * float2(0.7548776662, 0.5698402910));
}

struct RectLightShare {
    uint Light;
    float3 Diffuse;
    float3 Specular;
};

// More rect lights than these in one place stay without a shadow there.
static const uint MostRectLights = 8u;
// A rect light that brings less than this of every colour channel gets no ray.
static const float LeastShare = 0.02;

struct Blocked {
    bool Any;
    float PenumbraM;
};

Blocked TraceRectLight(GpuSceneGlobals Globals, GpuLocalLight Light, float3 Origin, float2 Point) {
    Blocked Result;
    const float2 Size = Light.RectSizeAndSource.xy;
    const float3 Right = Light.CookieRightAndTexture.xyz;
    const float3 Up = cross(Right, Light.DirectionAndCosOuter.xyz);
    const float3 Way = Light.PositionAndRange.xyz + Right * ((Point.x * 2.0 - 1.0) * Size.x) +
                       Up * ((Point.y * 2.0 - 1.0) * Size.y) - Origin;
    const float Distance = length(Way);
    // The mesh a light shines from does not stand in its way.
    const uint Mask = HasSourceMesh(Light) ? RayMaskShadowCasterNoLightSource : RayMaskShadowCaster;
    const Optional<float> Blocker = TraceBlocker(Globals, Origin, Way / Distance, Distance - 0.01, Mask);
    Result.Any = Blocker.hasValue;
    Result.PenumbraM =
        Blocker.hasValue ? 2.0 * max(Size.x, Size.y) * Blocker.value / max(Distance - Blocker.value, 0.01) : 0.0;
    return Result;
}

BlockedRectLights TraceRectLights(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 Origin, float3 V,
                          float3 N, float Roughness) {
    RectLightShare RectLights[MostRectLights];
    uint Count = 0u;
    float3 DiffuseSum = 1e-12;
    float3 SpecularSum = 1e-12;
    const uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    const float3x3 Frame = MakeViewFrame(N, V);
    const SpecularLobes Lobes = LoadSpecularLobes(Globals.AreaLightTableBindless, saturate(dot(N, V)), Roughness);
    const float3x3 SpecularFrame = mul(Lobes.F0ToCosine, Frame);
    for (uint Item = OffsetCount.x + OffsetCount.y; Item > OffsetCount.x; --Item) {
        const uint Index = LoadClusterLightIndex(Globals, Item - 1u);
        if (Index < Globals.FirstRectLight || Count == MostRectLights) {
            break;
        }
        const GpuLocalLight Light = LoadLocalLight(Globals, Index);
        const float Window = EvaluateRangeWindow(Light, P);
        if (Window <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, N)) {
            continue;
        }
        const RectCorners Corners = CornersFrom(Light, P);
        const float3 Radiance = Light.RadianceAndType.rgb * Window;
        RectLightShare RectLight;
        RectLight.Light = Index;
        RectLight.Diffuse = Radiance * CoveredCosine(Corners, Frame);
        RectLight.Specular = Radiance * (Lobes.Energy.x * CoveredCosine(Corners, SpecularFrame));
        DiffuseSum += RectLight.Diffuse;
        SpecularSum += RectLight.Specular;
        RectLights[Count++] = RectLight;
    }
    BlockedRectLights Result;
    Result.DiffuseAndPenumbra = 0.0;
    Result.Specular = 0.0;
    float WeightSum = 0.0;
    for (uint Item = 0u; Item < Count; ++Item) {
        const float3 Diffuse = RectLights[Item].Diffuse / DiffuseSum;
        const float3 Specular = RectLights[Item].Specular / SpecularSum;
        const float3 Most = max(Diffuse, Specular);
        const float Weight = max(Most.r, max(Most.g, Most.b));
        const GpuLocalLight Light = LoadLocalLight(Globals, RectLights[Item].Light);
        if (Weight < LeastShare || SelectLocalShadowTile(Light, P, Globals.LocalShadowCount) == 0xFFFFFFFFu) {
            continue;
        }
        const Blocked RectLight =
            TraceRectLight(Globals, Light, Origin, RectLightNoise(uint2(FragmentCoordinate), Item));
        if (RectLight.Any) {
            Result.DiffuseAndPenumbra += float4(Diffuse, RectLight.PenumbraM * Weight);
            Result.Specular.rgb += Specular;
            WeightSum += Weight;
        }
    }
    Result.DiffuseAndPenumbra.a /= max(WeightSum, 1e-6);
    return Result;
}

[shader("fragment")]
BlockedRectLights TraceMain(FullscreenOutput Input) {
    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float DeviceDepth = SampleDeviceDepth(Uv);
    const float3 ViewP = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    BlockedRectLights Result;
    Result.DiffuseAndPenumbra = 0.0;
    Result.Specular = 0.0;
    if (DeviceDepth < 1.0) {
        const float3 GeomN =
            CameraRelativeFromScreenView(Globals, ReconstructScreenViewNormal(Uv, ViewP, Push.DepthInverseResolution));
        const float3 P = CameraRelativeFromScreenView(Globals, ViewP);
        const PrepassSurface Surface = PrepassSurface.Unpack(
            BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0));
        Result = TraceRectLights(Globals, Input.Position.xy, P, P + GeomN * RayStartOffsetM(ViewP.z),
                             CameraRelativeFromScreenView(Globals, TowardEye(ViewP)), normalize(Surface.Normal),
                             Surface.Roughness);
    }
    const float PenumbraM = Result.DiffuseAndPenumbra.a;
    const float Share = QuadShare(PenumbraM, ViewP.z);
    Result.DiffuseAndPenumbra =
        float4(ShareInQuad(Result.DiffuseAndPenumbra.rgb, Share), StorePenumbra(PenumbraM, ViewP.z));
    Result.Specular.rgb = ShareInQuad(Result.Specular.rgb, Share);
    return Result;
}

[shader("fragment")]
RectLightRatios FilterMain(FullscreenOutput Input) {
    const uint2 Pixel = uint2(Input.Position.xy);
    const float2 Uv = (float2(Pixel) + 0.5) * Push.DepthInverseResolution;
    const float4 Center = LoadTraced(Uv);
    float3 Diffuse = Center.rgb;
    float3 Specular = LoadTracedSpecular(Uv);
    const float Turn = InterleavedGradientNoise(float2(Pixel) + 5.588238 * float(Push.NoiseFrame)) * 2.0 * Pi;
    const float RadiusPixels = FindFilterRadiusPixels(Uv, Center, Turn, 0.02);
    if (RadiusPixels > 0.0) {
        const SurfaceTaps Taps = MakeSurfaceTaps(Uv, RadiusPixels, Turn);
        float WeightSum = 1.0;
        for (int Tap = 0; Tap < FilterTaps; ++Tap) {
            const float3 UvAndWeight = Taps.Get(Tap);
            Diffuse += LoadTraced(UvAndWeight.xy).rgb * UvAndWeight.z;
            Specular += LoadTracedSpecular(UvAndWeight.xy) * UvAndWeight.z;
            WeightSum += UvAndWeight.z;
        }
        Diffuse /= WeightSum;
        Specular /= WeightSum;
    }
    RectLightRatios Result;
    Result.Diffuse = float4(1.0 - Diffuse, 1.0);
    Result.Specular = float4(1.0 - Specular, 1.0);
    return Result;
}
