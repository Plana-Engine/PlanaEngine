// Clustered local lights (point / spot) for the PBR and Toon shading paths.
//
// Textually included by PbrLit.slang after its Bindless resource declarations (LocalLightBuffers,
// ClusterUintBuffers) and before ToonShading.slang. Every entry point checks Globals.LocalLightCount first, so a
// scene without local lights runs none of this code.

// Cluster of a pixel: screen tile from the fragment position, exponential depth slice from the view depth
// (matches render::ComputeLightClusterIndex).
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

// Color of a spot light's cookie toward camera-relative position P (white without one). The cookie square fits around
// the outer cone: +U along the light's right, +V (image down) along its local -Y.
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
    // Level 0: compute passes (fog, particles) have no derivatives, and every pass must agree.
    return BindlessTextures[NonUniformResourceIndex(Texture)].SampleLevel(saturate(Uv), 0.0).rgb;
}

// IES profile brightness of a spot light toward camera-relative position P, its brightest direction 1 (1 without a
// profile). The lookup texture's U is the angle from the cone axis over 0..180 degrees, V the angle around it from
// the light's right toward its up over 0..360 degrees.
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
    // Level 0 as for cookies; V wraps around through the repeating material sampler.
    return BindlessTextures[NonUniformResourceIndex(Texture)].SampleLevel(Uv, 0.0).r;
}

// Direction toward the light and incoming radiance at camera-relative position P. Inverse-square falloff windowed
// to zero at the light's range, times the squared smooth spot cone, its cookie and its IES profile. Returns false when
// the light does not reach P.
bool EvaluateLocalLight(GpuLocalLight Light, float3 P, out float3 OutL, out float3 OutRadiance) {
    OutL = float3(0.0, 1.0, 0.0);
    OutRadiance = float3(0.0, 0.0, 0.0);
    float3 ToLight = Light.PositionAndRange.xyz - P;
    float DistanceSquared = dot(ToLight, ToLight);
    float Range = Light.PositionAndRange.w;
    float RangeSquared = Range * Range;
    if (DistanceSquared >= RangeSquared) {
        return false;
    }
    OutL = ToLight * rsqrt(max(DistanceSquared, 1e-8));
    float Ratio = DistanceSquared / RangeSquared;
    float Window = saturate(1.0 - Ratio * Ratio);
    float Attenuation = (Window * Window) / max(DistanceSquared, 0.01);
    if (Light.RadianceAndType.w > 0.5) {
        float CosAngle = dot(-OutL, Light.DirectionAndCosOuter.xyz);
        float Cone = saturate((CosAngle - Light.DirectionAndCosOuter.w) * Light.SpotParams.y);
        Attenuation *= Cone * Cone;
    }
    OutRadiance = Light.RadianceAndType.rgb * Attenuation;
    if (Light.RadianceAndType.w > 0.5 && Attenuation > 0.0) {
        OutRadiance *= EvaluateSpotCookie(Light, P) * EvaluateSpotIesProfile(Light, P);
    }
    return Attenuation > 0.0;
}

// Spot or point light shadow from its atlas tile (3x3 PCF, normal offset of ~1.5 tile texels at the receiver
// distance; a point light uses the cube face tile that covers P). 1 = lit; lights without tiles this frame are lit.
float EvaluateLocalShadow(GpuSceneGlobals Globals, GpuLocalLight Light, float3 P, float3 GeomN) {
    uint Tile = SelectLocalShadowTile(Light, P, Globals.LocalShadowCount);
    if (Tile == 0xFFFFFFFFu) {
        return 1.0;
    }
    GpuLocalShadow Shadow = LocalShadowBuffers[NonUniformResourceIndex(Globals.LocalShadowBufferBindless)][Tile];
    float Texel = Globals.LocalShadowAtlasTexel;
    float TileTexels = max(Shadow.AtlasRect.z / max(Texel, 1e-8), 1.0);
    float TangentHalfFov = LocalShadowTangentHalfFov(Light, TileTexels);
    float Distance = length(Light.PositionAndRange.xyz - P);
    float TexelWorld = Distance * (2.0 * TangentHalfFov) / TileTexels;
    float3 Biased = P + GeomN * (TexelWorld * 1.5);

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
    float2 TileMin = Shadow.AtlasRect.xy + Texel * 1.5;
    float2 TileMax = Shadow.AtlasRect.xy + Shadow.AtlasRect.zw - Texel * 1.5;
    float RefDepth = saturate(Ndc.z - 0.00005);

    float Sum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 SampleUv = clamp(AtlasUv + float2(float(Dx), float(Dy)) * Texel, TileMin, TileMax);
            Sum += BindlessShadowArrays[NonUniformResourceIndex(Globals.LocalShadowAtlasBindless)]
                       .SampleCmpLevelZero(float3(SampleUv, 0.0), RefDepth);
        }
    }
    return Sum / 9.0;
}

// Offset and count of the pixel's cluster in ClusterLightIndexBindless.
// Reflection probe captures set ClusterTilesX = 0: their cube face views have no cluster grid, so every light is
// visited (LoadClusterLightIndex then returns the slot itself).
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

// Cook-Torrance GGX from every local light of the pixel's cluster (same BRDF as the sun term).
float3 EvaluateLocalLightsPbr(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 GeomN,
                              PbrSurface Surface) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    uint2 OffsetCount = LoadLocalLightCluster(Globals, FragmentCoordinate, P);
    for (uint Item = 0u; Item < OffsetCount.y; ++Item) {
        GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, OffsetCount.x + Item));
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        if (dot(Surface.N, L) <= 0.0) {
            continue;
        }
        Radiance *= EvaluateLocalShadow(Globals, Light, P, GeomN);
        Sum += EvaluatePbrDirectLight(Surface, L, Radiance);
    }
    return Sum;
}

// Toon fill / color lights: every local light except the Toon key light adds a ramp-banded soft color term plus a
// back-light rim, so stage colors show on characters while the key light alone shapes the face shadow.
float3 EvaluateLocalLightsToon(GpuSceneGlobals Globals, float2 FragmentCoordinate, float3 P, float3 N, float3 GeomN,
                               float3 V, float3 BaseColor, uint SkipLightIndex) {
    float3 Sum = float3(0.0, 0.0, 0.0);
    float NdotV = saturate(dot(N, V));
    float RimShape = pow(1.0 - NdotV, 4.0);
    float DiffuseScale = Globals.ToonLightParams.x / Pi;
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
        // Cap each light's exposed diffuse radiance (hue kept), like the key light + fill cap in ToonShading.
        float Peak = max(Radiance.r, max(Radiance.g, Radiance.b)) * DiffuseScale;
        if (Peak > Globals.ToonLightLimitParams.x) {
            Radiance *= Globals.ToonLightLimitParams.x / Peak;
        }
        float HalfLambert = dot(N, L) * 0.5 + 0.5;
        float Band = smoothstep(0.45, 0.65, HalfLambert);
        float Wrap = lerp(0.15, 1.0, Band) * saturate(HalfLambert * 2.0);
        float BackLight = saturate(dot(L, -V) * 0.5 + 0.5);
        float Rim = RimShape * BackLight;
        Sum += Radiance * (BaseColor * (Wrap * DiffuseScale) +
                           lerp(BaseColor, float3(1.0, 1.0, 1.0), 0.5) * (Rim * 0.35));
    }
    return Sum;
}
