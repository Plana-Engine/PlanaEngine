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

#ifdef SOFT_SHADOWS
static const bool RECT_SOFT = true;
static const bool RECT_TRACE = true;
static const int RECT_RAYS = 4;
static const int RECT_STEPS = 4;
static const bool RECT_EARLY = true;
static bool RectFaint = false;
static const float RECT_MIN = 0.002;
static const bool RECT_JITTER = true;
static const int RECT_SEARCH = 12;
static const int RECT_TAPS = 6;
static const float RECT_REACH = 2.0;

// A point in the light's rectangle, from its center: a disc sample moved out to the square around it.
float3 RectSample(GpuLocalLight Light, float Fraction, float Angle) {
    float2 D = float2(cos(Angle), sin(Angle));
    D *= Fraction / max(abs(D.x), abs(D.y));
    float3 Up = cross(Light.CookieRightAndTexture.xyz, Light.DirectionAndCosOuter.xyz);
    return Light.CookieRightAndTexture.xyz * (D.x * Light.RectSizeAndSource.x) + Up * (D.y * Light.RectSizeAndSource.y);
}

// Where a direction from the light meets its cube shadow map: atlas UV and the distance along the face's axis.
float3 CubeShadowUv(GpuSceneGlobals Globals, uint FirstTile, float InvTangent, float3 D) {
    const float3 A = abs(D);
    float3 Face;  // right, up, face
    float W;
    if (A.x >= A.y && A.x >= A.z) {
        W = A.x;
        Face = D.x >= 0.0 ? float3(D.z, D.y, 0.0) : float3(-D.z, D.y, 1.0);
    } else if (A.y >= A.z) {
        W = A.y;
        Face = D.y >= 0.0 ? float3(D.x, D.z, 2.0) : float3(-D.x, D.z, 3.0);
    } else {
        W = A.z;
        Face = D.z >= 0.0 ? float3(-D.x, D.y, 4.0) : float3(D.x, D.y, 5.0);
    }
    const float4 Rect = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)]
                                          [FirstTile + uint(Face.z)].AtlasRect;
    const float2 Uv = Rect.xy + (float2(Face.x, -Face.y) * (InvTangent / W) * 0.5 + 0.5) * Rect.zw;
    return float3(Uv, W);
}

float EvaluateRectShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN, uint ReceiverCharacter) {
    static const bool RECT_HARDWARE = true;
    if (RECT_HARDWARE && Globals.HasRayScene != 0u && ReceiverCharacter == NoCharacter) {
        return RectHardwareRays(Globals, Light, P, GeomN);
    }
    const float3 FromLight = P - Light.PositionAndRange.xyz;
    const uint FirstTile = uint(Light.SpotParams.w + 0.5);
    const float Far = Light.PositionAndRange.w;
    const float Near = max(0.05, Far * 0.002);
    const float TileTexels =
        max(LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][FirstTile].AtlasRect.z /
                Globals.LocalShadowAtlasTexel, 1.0);
    const float InvTangent = 1.0 / LocalShadowTangentHalfFov(Light, TileTexels);
    const float3 Start = FromLight + GeomN * (length(FromLight) * 3.0 / TileTexels);
    const float Plane = dot(Start, GeomN);
    const float Turn = frac(52.9829189 * frac(dot(ShadowPixel, float2(0.06711056, 0.00583715))) +
                            float(Globals.NoiseFrame) * 0.61803399) * 6.2831853;
    const float Step = RECT_JITTER ? frac(52.9829189 * frac(dot(ShadowPixel + float2(47.0, 17.0), float2(0.06711056, 0.00583715))) + float(Globals.NoiseFrame) * 0.75487767) : 0.5;
    if (RECT_TRACE) {
        const float StepShift = frac(52.9829189 * frac(dot(ShadowPixel + float2(11.0, 83.0), float2(0.06711056, 0.00583715))) + float(Globals.NoiseFrame) * 0.56984029);
        float Open = 0.0;
        for (int R = 0; R < RECT_RAYS; ++R) {
            const float2 Sample = frac(float2(Step, StepShift) + float2(float(R) * 0.75487767, float(R) * 0.56984029)) * 2.0 - 1.0;
            const float3 Up = cross(Light.CookieRightAndTexture.xyz, Light.DirectionAndCosOuter.xyz);
            const float3 Target = Light.CookieRightAndTexture.xyz * (Sample.x * Light.RectSizeAndSource.x) + Up * (Sample.y * Light.RectSizeAndSource.y);
            const float Edge = frac(Turn * 0.15915494 + float(R) * 0.61803399);
            float From = 0.0;
            bool Blocked = false;
            for (int K = 0; K < RECT_STEPS && !Blocked; ++K) {
                const float To = min((float(K) + 0.5 + Edge) / float(RECT_STEPS), 1.0);
                const float Along = lerp(From, To, frac(Edge * 7.0 + float(K) * 0.61803399 + StepShift));
                const float3 Ray = lerp(Start, Target, Along);
                const float3 At = CubeShadowUv(Globals, FirstTile, InvTangent, Ray);
                const float RayPlane = dot(Ray, GeomN) / Plane;
                const float OwnW = RayPlane > 1e-4 ? At.z / RayPlane : 1e10;
                const float Depth = BindlessShadowDepthArrays[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)]
                                        .Load(int4(int2(At.xy / Globals.LocalShadowAtlasTexel), 0, 0)).r;
                const float BlockerW = Far * Near / (Far - Depth * (Far - Near));
                // Where along the ray it reaches the depth of that blocker.
                const float Meets = 1.0 - (BlockerW / At.z) * (1.0 - Along);
                Blocked = Meets > max(From, 0.0005) && Meets <= To && BlockerW < OwnW * 0.9995;
                From = To;
            }
            Open += Blocked ? 0.0 : 1.0;
        }
        return Open / float(RECT_RAYS);
    }
    float HitSum = 0.0;
    float Blockers = 0.0;
    int I;
    for (I = 0; I < RECT_SEARCH; ++I) {
        const float Reach = (float(I) + Step) / float(RECT_SEARCH) * RECT_REACH;
        float3 Ray = Start + RectSample(Light, 1.0, float(I) * 2.39996323 + Turn) * Reach;
        const float Along = dot(Ray, GeomN);
        Ray *= (Along * Plane > 0.0) ? min(Plane / Along, 4.0) : 1.0;
        const float3 At = CubeShadowUv(Globals, FirstTile, InvTangent, Ray);
        const float Depth = BindlessShadowDepthArrays[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)]
                                .Load(int4(int2(At.xy / Globals.LocalShadowAtlasTexel), 0, 0)).r;
        const float BlockerW = Far * Near / (Far - Depth * (Far - Near));
        const float Hit = (At.z - BlockerW) / BlockerW;
        if (Hit > 0.0005 && Reach <= Hit) {
            HitSum += min(Hit, 16.0);
            Blockers += 1.0;
        }
    }
    if (Blockers == 0.0) {
        return 1.0;
    }
    if (RECT_EARLY && Blockers == float(RECT_SEARCH) && ReceiverCharacter == NoCharacter) {
        return 0.0;
    }
    const float Radius = HitSum / Blockers;
    float Lit = 0.0;
    for (I = 0; I < RECT_TAPS; ++I) {
        const float Fraction = sqrt((float(I) + Step) / float(RECT_TAPS));
        float3 Ray = Start + RectSample(Light, Fraction, float(I) * 2.39996323 + Turn) * Radius;
        const float Along = dot(Ray, GeomN);
        Ray *= (Along * Plane > 0.0) ? min(Plane / Along, 4.0) : 1.0;
        const float3 At = CubeShadowUv(Globals, FirstTile, InvTangent, Ray);
        const float Ref = Far * (At.z - Near) / (At.z * (Far - Near));
        Lit += SampleShadowTap(Globals.LocalShadowAtlasBindless, Globals.LocalCasterMapBindless, At.xy, 0.0,
                               saturate(Ref - 0.00005), ReceiverCharacter);
    }
    return Lit / float(RECT_TAPS);
}
#endif

float EvaluateLocalShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN,
                          uint ReceiverCharacter = NoCharacter) {
    uint Tile = SelectLocalShadowTile(Light, P, Globals.LocalShadowCount);
    if (Tile == 0xFFFFFFFFu) {
        return 1.0;
    }
#ifdef SOFT_SHADOWS
    if (RECT_SOFT && !RectFaint && IsRectLocalLight(Light)) {
        return EvaluateRectShadow(Globals, Light, P, GeomN, ReceiverCharacter);
    }
#endif
    GpuLocalShadow Shadow = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][Tile];
    float Texel = Globals.LocalShadowAtlasTexel;
    float FilterRadius = Globals.LocalShadowFilterScale;
    float TileTexels = max(Shadow.AtlasRect.z / max(Texel, 1e-8), 1.0);
    float TangentHalfFov = LocalShadowTangentHalfFov(Light, TileTexels);
    float Distance = length(Light.PositionAndRange.xyz - P);
    float TexelWorld = Distance * (2.0 * TangentHalfFov) / TileTexels;
    float3 Biased = P + GeomN * (TexelWorld * (FilterRadius + 0.5));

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
    float2 TileMin = Shadow.AtlasRect.xy + Texel * (FilterRadius + 0.5);
    float2 TileMax = Shadow.AtlasRect.xy + Shadow.AtlasRect.zw - Texel * (FilterRadius + 0.5);
    float RefDepth = saturate(Ndc.z - 0.00005);

    float Sum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 SampleUv = clamp(AtlasUv + float2(float(Dx), float(Dy)) * (Texel * FilterRadius), TileMin, TileMax);
            Sum += SampleShadowTap(Globals.LocalShadowAtlasBindless, Globals.LocalCasterMapBindless, SampleUv, 0.0,
                                   RefDepth, ReceiverCharacter);
        }
    }
    return Sum / 9.0;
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
    const float3 N = CoatReflects ? Surface.ClearcoatN : Surface.N;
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
        if (!EvaluatePointOrSpotLight(Light, P, L, Radiance) || dot(Surface.N, L) <= 0.0) {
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

float3 EvaluateRectLightsPbr(GpuSceneGlobals Globals, float3 P, float3 GeomN, PbrSurface ReceivingSurface,
                             float ReflectedShare, uint EndItem, uint Item) {
    PbrSurface Surface = ReceivingSurface;
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (; Item < EndItem; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Item));
        float Reach = EvaluateRangeWindow(Light, P);
        if (Reach <= 0.0 || !IsRectLit(Light, P) || !IsRectAboveHorizon(Light, P, Surface.N)) {
            continue;
        }
#ifdef SOFT_SHADOWS
        LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);
        const float3 Arriving = EvaluateRectLightPbr(Globals.AreaLightTableBindless, Light, P, Surface) *
                                (Light.RadianceAndType.rgb * Reach);
        RectFaint = max(Arriving.r, max(Arriving.g, Arriving.b)) < RECT_MIN;
        Sum += Arriving * EvaluateLocalShadow(Globals, Light, P, GeomN);
        RectFaint = false;
#else
        Reach *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        if (Reach <= 0.0) {
            continue;
        }
        LeaveOutTracedHighlight(Light, P, ReflectedShare, Surface);
        Sum += EvaluateRectLightPbr(Globals.AreaLightTableBindless, Light, P, Surface) *
               (Light.RadianceAndType.rgb * Reach);
#endif
    }
    return Sum;
}

// The renderer sorts the lights by kind and a cluster keeps that order, so that each kind has a loop without the code
// the others need: plain points and spots, points and spots with a source mesh, rectangles.
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                              PbrSurface Surface, float ReflectedShare) {
    const uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    const uint EndItem = OffsetCount.x + OffsetCount.y;
    uint Item = OffsetCount.x;
    float3 Sum = EvaluatePointAndSpotLightsPbr<false>(Globals, P, GeomN, Surface, ReflectedShare,
                                                      Globals.FirstLightWithSource, EndItem, Item);
    Sum += EvaluatePointAndSpotLightsPbr<true>(Globals, P, GeomN, Surface, ReflectedShare, Globals.FirstRectLight,
                                               EndItem, Item);
    return Sum + EvaluateRectLightsPbr(Globals, P, GeomN, Surface, ReflectedShare, EndItem, Item);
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
                                          lerp(BaseColor, float3(1.0, 1.0, 1.0), 0.5) * (Rim * 0.35));
        Accumulated = CombineToonLocalLight(Accumulated, Contribution, ValuePreserve);
    }
    return Accumulated;
}
