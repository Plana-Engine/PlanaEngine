#include "ShadowTap.slang"
#include "AreaLights.slang"

uint ComputeLocalLightCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float ViewDepth) {
    float2 TileUv = max(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, float2(0.0, 0.0));
    uint TileX = min(uint(TileUv.x * float(Globals.ClusterTilesX)), Globals.ClusterTilesX - 1u);
    uint TileY = min(uint(TileUv.y * float(Globals.ClusterTilesY)), Globals.ClusterTilesY - 1u);
    float SliceF = log(max(ViewDepth, 1e-4)) * Globals.ClusterZParams.x + Globals.ClusterZParams.y;
    uint Slice = uint(clamp(SliceF, 0.0, float(Globals.ClusterSlices - 1u)));
    return (Slice * Globals.ClusterTilesY + TileY) * Globals.ClusterTilesX + TileX;
}

GpuLocalLight LoadLocalLight(GpuSceneGlobals Globals, uint LightIndex) {
    return LocalLightBuffers[NonUniformResourceIndex(Globals.LocalLightBufferBindless)][LightIndex];
}

float3 EvaluateSpotCookie(GpuLocalLight Light, float3 P) {
    float Slot = Light.CookieRightAndTexture.w;
    if (Slot < 0.5) {
        return float3(1.0, 1.0, 1.0);
    }
    float3 Forward = Light.DirectionAndCosOuter.xyz;
    float3 Right = Light.CookieRightAndTexture.xyz;
    float3 Up = cross(Right, Forward);
    float3 FromLight = P - Light.PositionAndRange.xyz;
    float Depth = max(dot(FromLight, Forward), 1e-4);
    float CosOuter = Light.DirectionAndCosOuter.w;
    float TangentOuter = sqrt(max(1.0 - CosOuter * CosOuter, 0.0)) / max(CosOuter, 1e-4);
    float2 Plane = float2(dot(FromLight, Right), dot(FromLight, Up)) / (Depth * TangentOuter);
    float2 Uv = float2(0.5 + 0.5 * Plane.x, 0.5 - 0.5 * Plane.y);
    uint Texture = uint(Slot) - 1u;
    return BindlessTextures[NonUniformResourceIndex(Texture)].SampleLevel(saturate(Uv), 0.0).rgb;
}

float EvaluateSpotIesProfile(GpuLocalLight Light, float3 P) {
    float Slot = Light.IesProfile.x;
    if (Slot < 0.5) {
        return 1.0;
    }
    float3 Forward = Light.DirectionAndCosOuter.xyz;
    float3 Right = Light.CookieRightAndTexture.xyz;
    float3 Up = cross(Right, Forward);
    float3 Direction = normalize(P - Light.PositionAndRange.xyz);
    float Vertical = acos(clamp(dot(Direction, Forward), -1.0, 1.0)) * (1.0 / Pi);
    float Horizontal = atan2(dot(Direction, Up), dot(Direction, Right)) * (0.5 / Pi);
    float2 Uv = float2(Vertical, Horizontal < 0.0 ? Horizontal + 1.0 : Horizontal);
    uint Texture = uint(Slot) - 1u;
    return BindlessTextures[NonUniformResourceIndex(Texture)].SampleLevel(Uv, 0.0).r;
}

// How much of the highlight of a light's source mesh is left to reflection rays; the light adds the rest. A ray finds a
// large source on a smooth surface and misses a small one on a rough surface, so the two are weighed against each other
// (balance heuristic, Veach 1997): the density of the reflection rays toward the part of the source nearest the mirror
// direction, times the solid angle of the source, whose visible area is a quarter of its surface on average.
float TracedHighlightShare(GpuLocalLight Light, float3 P, float3 N, float3 Mirror, float Roughness) {
    float Area = Light.RectSizeAndSource.w;
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float Radius = IsRectLocalLight(Light) ? length(Light.RectSizeAndSource.xy) : sqrt(Area / (4.0 * Pi));
    float3 CenterToRay = max(dot(ToLight, Mirror), 0.0) * Mirror - ToLight;
    float3 Nearest = ToLight + CenterToRay * saturate(Radius / max(length(CenterToRay), 1e-4));
    float NdotV = max(dot(N, Mirror), 1e-2);
    float3 V = 2.0 * dot(N, Mirror) * N - Mirror;
    float3 H = normalize(normalize(Nearest) + V);
    float Alpha = max(Roughness * Roughness, 1e-3);
    float AlphaSquared = Alpha * Alpha;
    float Masking = 2.0 * NdotV / (NdotV + sqrt(AlphaSquared + (1.0 - AlphaSquared) * NdotV * NdotV));
    float RayDensity = Masking * DistributionGgx(saturate(dot(N, H)), Roughness) / (4.0 * NdotV);
    float Expected = RayDensity * Area * 0.25 / max(dot(ToLight, ToLight), 1e-4);
    return Expected / (1.0 + Expected);
}

// Fades a light to nothing at its range.
float EvaluateRangeWindow(GpuLocalLight Light, float3 P) {
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float Ratio = dot(ToLight, ToLight) / (Light.PositionAndRange.w * Light.PositionAndRange.w);
    float Window = saturate(1.0 - Ratio * Ratio);
    return Window * Window;
}

// The light a point or a spot sends to a point in the air.
bool EvaluatePointOrSpotLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    OutL = float3(0.0, 1.0, 0.0);
    OutRadiance = float3(0.0, 0.0, 0.0);
    float Attenuation = EvaluateRangeWindow(Light, P);
    if (Attenuation <= 0.0) {
        return false;
    }
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float DistanceSquared = dot(ToLight, ToLight);
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
    Attenuation /= max(DistanceSquared, 0.01);
    if (IsSpotLocalLight(Light)) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Attenuation *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Attenuation;
    if (IsSpotLocalLight(Light) && Attenuation > 0.0) {
        OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);
    }
    return Attenuation > 0.0;
}

// The light any light sends to a point in the air, with a rectangle taken as one direction.
bool EvaluateLocalLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    if (!IsRectLocalLight(Light)) {
        return EvaluatePointOrSpotLight(Light, P, OutL, OutRadiance);
    }
    float3 Irradiance = RectVectorIrradiance(Light, P);
    float Size = length(Irradiance);
    OutL = Irradiance / max(Size, 1e-8);
    OutRadiance = Light.RadianceAndType.rgb * (Size * EvaluateRangeWindow(Light, P));
    return Size > 0.0;
}

// The same depth maps as BindlessShadowArrays, read without the comparison.
[[vk::binding(3, 0)]] Sampler2DArray BindlessShadowDepths[];

static const uint PenumbraTapCount = 32u;
static const float PenumbraMaxRadiusTexels = 24.0;

float2 DiscPoint(uint Index, uint Count) {
    const float Angle = float(Index) * 2.39996323;
    return sqrt((float(Index) + 0.5) / float(Count)) * float2(cos(Angle), sin(Angle));
}

// Radius in texels of the blur that the size of the light's source mesh gives the shadow at a receiver, 0 where nothing
// blocks the light and -1 for a light without a size (Fernando, "Percentage-Closer Soft Shadows", 2005).
float LocalPenumbraRadiusTexels(GpuSceneGlobals Globals, GpuLocalLight Light, GpuLocalShadow Shadow, float4 Clip,
                                float2 AtlasUv, float RefDepth, float TexelsPerTangent, float2 TileMin, float2 TileMax,
                                uint ReceiverCharacter) {
    if (!HasSourceMesh(Light) || IsRectLocalLight(Light)) {
        return -1.0;
    }
    const float SourceRadius = sqrt(Light.RectSizeAndSource.w / (4.0 * Pi));
    const float3 DepthRow = Shadow.CameraRelativeViewProj[2].xyz;
    const float3 DistanceRow = Shadow.CameraRelativeViewProj[3].xyz;
    const float DepthScale = dot(DepthRow, DistanceRow) / dot(DistanceRow, DistanceRow);
    const float DepthOffset = Clip.z - DepthScale * Clip.w;

    const float Texel = Globals.LocalShadowAtlasTexel;
    const float SearchTexels =
        clamp(SourceRadius * 3.0 / Clip.w * TexelsPerTangent, 2.0, PenumbraMaxRadiusTexels);
    Sampler2DArray Depths = BindlessShadowDepths[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)];
    uint Width;
    uint Height;
    uint Layers;
    Depths.GetDimensions(Width, Height, Layers);
    float BlockerSum = 0.0;
    float BlockerCount = 0.0;
    for (uint Index = 0u; Index < 16u; ++Index) {
        const float2 Uv = clamp(AtlasUv + DiscPoint(Index, 16u) * SearchTexels * Texel, TileMin, TileMax);
        const int2 At = int2(Uv / Texel);
        const float Depth = Depths.Load(int4(At, 0, 0)).r;
        if (Depth >= RefDepth ||
            (ReceiverCharacter != NoCharacter && Globals.LocalCasterMapBindless != 0xFFFFFFFFu &&
             LoadCasterCharacter(Globals.LocalCasterMapBindless, At, int2(int(Width), int(Height))) ==
                 ReceiverCharacter)) {
            continue;
        }
        BlockerSum += DepthOffset / (Depth - DepthScale);
        BlockerCount += 1.0;
    }
    if (BlockerCount == 0.0) {
        return 0.0;
    }
    const float Blocker = BlockerSum / BlockerCount;
    return min(SourceRadius * max(Clip.w - Blocker, 0.0) / (Blocker * Clip.w) * TexelsPerTangent,
               PenumbraMaxRadiusTexels);
}

float EvaluateLocalShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN,
                          uint ReceiverCharacter = NoCharacter) {
    uint Tile = SelectLocalShadowTile(Light, P, Globals.LocalShadowCount);
    if (Tile == 0xFFFFFFFFu) {
        return 1.0;
    }
    GpuLocalShadow Shadow = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][Tile];
    float Texel = Globals.LocalShadowAtlasTexel;
    const float FilterScale = Globals.LocalShadowFilterScale;
    const float FilterReach = 2.0 * FilterScale + 0.5;
    float TileTexels = max(Shadow.AtlasRect.z / max(Texel, 1e-8), 1.0);
    float TangentHalfFov = LocalShadowTangentHalfFov(Light, TileTexels);
    float Distance = length(Light.PositionAndRange.xyz - P);
    float TexelWorld = Distance * (2.0 * TangentHalfFov) / TileTexels;
    float3 Biased = P + GeomN * (TexelWorld * FilterReach);

    float4 Clip = mul(Shadow.CameraRelativeViewProj, float4(Biased, 1.0));
    if (Clip.w <= 1e-5) {
        return 1.0;
    }
    float3 Ndc = Clip.xyz / Clip.w;
    float2 Uv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    if (Uv.x <= 0.0 || Uv.x >= 1.0 || Uv.y <= 0.0 || Uv.y >= 1.0 || Ndc.z <= 0.0 || Ndc.z >= 1.0) {
        return 1.0;
    }
    float2 AtlasUv = Shadow.AtlasRect.xy + Uv * Shadow.AtlasRect.zw;
    const float2 TileMin = Shadow.AtlasRect.xy + Texel * 0.5;
    const float2 TileMax = Shadow.AtlasRect.xy + Shadow.AtlasRect.zw - Texel * 0.5;
    float RefDepth = saturate(Ndc.z - 0.00005);

    const float Radius = LocalPenumbraRadiusTexels(Globals, Light, Shadow, Clip, AtlasUv, RefDepth,
                                                   TileTexels / (2.0 * TangentHalfFov), TileMin, TileMax,
                                                   ReceiverCharacter);
    if (Radius > 2.0 * FilterScale) {
        float Lit = 0.0;
        for (uint Index = 0u; Index < PenumbraTapCount; ++Index) {
            const float2 Tap = clamp(AtlasUv + DiscPoint(Index, PenumbraTapCount) * Radius * Texel, TileMin, TileMax);
            Lit += SampleShadowTap(Globals.LocalShadowAtlasBindless, Globals.LocalCasterMapBindless, Tap, 0.0, RefDepth,
                                   ReceiverCharacter);
        }
        return Lit / float(PenumbraTapCount);
    }
    return SampleShadowSmooth(Globals.LocalShadowAtlasBindless, Globals.LocalCasterMapBindless, AtlasUv, Texel,
                              FilterScale, TileMin, TileMax, 0.0, RefDepth, ReceiverCharacter);
}

uint2 LoadLocalLightCluster(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 CameraRelativePosition) {
    if (Globals.ClusterTilesX == 0u) {
        return uint2(0u, Globals.LocalLightCount);
    }
    float ViewDepth = -mul(Globals.CameraRelativeView, float4(CameraRelativePosition, 1.0)).z;
    uint Cluster = ComputeLocalLightCluster(Globals, FragmentCoordinate, ViewDepth);
    uint OffsetSlot = Cluster * 2u;
    return uint2(ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot],
                 ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot + 1u]);
}

uint LoadClusterLightIndex(GpuSceneGlobals Globals, uint Slot) {
    if (Globals.ClusterTilesX == 0u) {
        return Slot;
    }
    return ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterLightIndexBindless)][Slot];
}

// Leaves out of the highlight what reflections already show of the light's source mesh.
void LeaveOutTracedHighlight(GpuLocalLight Light, float3 P, float ReflectedShare, inout PbrSurface Surface) {
    Surface.HighlightShare = 1.0;
    Surface.ClearcoatHighlightShare = 1.0;
    if (ReflectedShare <= 0.0 || !HasSourceMesh(Light)) {
        return;
    }
    const bool CoatReflects = Surface.ClearcoatFactor > 0.0;
    const float3 N = CoatReflects ? Surface.GeomN : Surface.N;
    const float Roughness = CoatReflects ? Surface.ClearcoatRoughness : Surface.Roughness;
    const float Share = 1.0 - ReflectedShare * TracedHighlightShare(Light, P, N, reflect(-Surface.V, N), Roughness);
    if (CoatReflects) {
        Surface.ClearcoatHighlightShare = Share;
    } else {
        Surface.HighlightShare = Share;
    }
}

// Adds the lights of a cluster from slot Item up to the light EndLight, and leaves Item at the first one after them.
float3 EvaluatePointAndSpotLightsPbr<let HasSource : bool>(GpuSceneGlobals Globals, float3 P, float3 GeomN,
                                                           PbrSurface ReceivingSurface, float ReflectedShare,
                                                           uint EndLight, uint EndItem, inout uint Item) {
    PbrSurface Surface = ReceivingSurface;
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (; Item < EndItem; ++Item) {
        const uint LightIndex = LoadClusterLightIndex(Globals, Item);
        if (LightIndex >= EndLight) {
            break;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float3 L;
        float3 Radiance;
        if (!EvaluatePointOrSpotLight(Light, P, L, Radiance) || dot(Surface.N, L) <= 0.0 || dot(GeomN, L) <= 0.0) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        if (HasSource) {
            LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);
        }
        Sum += EvaluatePbrDirectLight(Surface, L, Radiance);
    }
    return Sum;
}

// How much of the light of all panels arrives, by colour channel.
struct TracedPanelShadow {
    float3 Diffuse;
    float3 Specular;
};

float3 EvaluateRectLightsPbr(GpuSceneGlobals Globals, float3 P, float3 GeomN, PbrSurface ReceivingSurface,
                             float ReflectedShare, uint EndItem, uint Item, Optional<TracedPanelShadow> TracedShadow) {
    PbrSurface Surface = ReceivingSurface;
    RectReflection Sum;
    Sum.Diffuse = 0.0;
    Sum.Specular = 0.0;
    for (; Item < EndItem; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Item));
        float Reach = EvaluateRangeWindow(Light, P);
        if (Reach <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, Surface.N)) {
            continue;
        }
        Reach *= TracedShadow.hasValue ? 1.0 : EvaluateLocalShadow(Globals, Light, P, GeomN);
        if (Reach <= 0.0) {
            continue;
        }
        LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);
        const RectReflection One = EvaluateRectLightPbr(Globals.AreaLightTableBindless, Light, P, Surface);
        Sum.Diffuse += One.Diffuse * (Light.RadianceAndType.rgb * Reach);
        Sum.Specular += One.Specular * (Light.RadianceAndType.rgb * Reach);
    }
    if (TracedShadow.hasValue) {
        return Sum.Diffuse * TracedShadow.value.Diffuse + Sum.Specular * TracedShadow.value.Specular;
    }
    return Sum.Diffuse + Sum.Specular;
}

// The renderer sorts the lights by kind and a cluster keeps that order, so that each kind has a loop without the code
// the others need: plain points and spots, points and spots with a source mesh, rectangles.
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                              PbrSurface Surface, float ReflectedShare, Optional<TracedPanelShadow> TracedRectShadow) {
    const uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    const uint EndItem = OffsetCount.x + OffsetCount.y;
    uint Item = OffsetCount.x;
    float3 Sum = EvaluatePointAndSpotLightsPbr<false>(Globals, P, GeomN, Surface, ReflectedShare,
                                                      Globals.FirstLightWithSource, EndItem, Item);
    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,
                                               EndItem, Item);
    return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item, TracedRectShadow);
}

float3 CombineToonLocalLight(float3 Accumulated, float3 Contribution, float ValuePreserve) {
    float3 LinearSum = Accumulated + Contribution;
    if (ValuePreserve <= 1e-4) {
        return LinearSum;
    }
    float PeakAccumulated = max(Accumulated.r, max(Accumulated.g, Accumulated.b));
    float PeakContribution = max(Contribution.r, max(Contribution.g, Contribution.b));
    float PeakMax = max(PeakAccumulated, PeakContribution);
    float3 SumHsv = ToonRgbToHsv(LinearSum);
    SumHsv.z = lerp(SumHsv.z, PeakMax, ValuePreserve);
    return ToonHsvToRgb(SumHsv);
}

float3 EvaluateLocalLightsToon(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 N, float3 GeomN,
                               float3 V, float3 BaseColor, uint SkipLightIndex, float LightMax) {
    float3 Accumulated = float3(0.0, 0.0, 0.0);
    float NdotV = saturate(dot(N, V));
    float RimShape = pow(1.0 - NdotV, 4.0);
    float DiffuseScale = Globals.ToonLightParams.x / Pi;
    float ValuePreserve = saturate(Globals.GetLocalValueKeep());
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        uint LightIndex = LoadClusterLightIndex(Globals, OffsetCount.x + Item);
        if (LightIndex == SkipLightIndex) {
            continue;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        float Peak = max(Radiance.r, max(Radiance.g, Radiance.b)) * DiffuseScale;
        if (Peak > LightMax) {
            Radiance *= LightMax / Peak;
        }
        float HalfLambert = dot(N, L) * 0.5 + 0.5;
        float Band = smoothstep(0.45, 0.65, HalfLambert);
        float Wrap = lerp(0.15, 1.0, Band) * saturate(HalfLambert * 2.0);
        float BackLight = saturate(dot(L, -V) * 0.5 + 0.5);
        float Rim = RimShape * BackLight;
        float3 Contribution = Radiance * (BaseColor * (Wrap * DiffuseScale) +
                                          lerp(BaseColor, ToonHighlightTint(BaseColor), 0.5) * (Rim * 0.35));
        Accumulated = CombineToonLocalLight(Accumulated, Contribution, ValuePreserve);
    }
    return Accumulated;
}
