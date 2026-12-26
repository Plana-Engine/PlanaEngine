module PbrCommon;

__exported import GpuTypes;

public static const float Pi = 3.14159265359;

public static const uint ShadingModelLitPbr = 0u;
public static const uint ShadingModelUnlit = 1u;
public static const uint ShadingModelToon = 2u;

public static const uint VisualizationModeLit = 0u;
public static const uint VisualizationModeWorldNormal = 1u;
public static const uint VisualizationModeOrmMaterial = 2u;
public static const uint VisualizationModeCsmCascades = 3u;
public static const uint VisualizationModeScreenOcclusion = 4u;
public static const uint VisualizationModeToonRamp = 5u;
public static const uint VisualizationModeToonShadow = 6u;
public static const uint VisualizationModeToonFaceSdf = 7u;
public static const uint VisualizationModePartRole = 8u;
public static const uint VisualizationModeUnlit = 9u;
public static const uint VisualizationModeBaseColor = 10u;
public static const uint VisualizationModeLightingOnly = 11u;
public static const uint VisualizationModeDetailLighting = 12u;
public static const uint VisualizationModeRoughness = 13u;
public static const uint VisualizationModeMetallic = 14u;
public static const uint VisualizationModeShadingModel = 15u;
public static const uint VisualizationModeWireframe = 16u;
public static const uint VisualizationModeMeshLod = 17u;
public static const uint VisualizationModeSceneDepth = 18u;
public static const uint VisualizationModeMotionVectors = 19u;
public static const uint VisualizationModeLightComplexity = 20u;
public static const uint VisualizationModeScreenReflections = 21u;

public bool VisualizationModeHidesSky(uint Mode) {
    return Mode == VisualizationModeRoughness || Mode == VisualizationModeMetallic ||
           Mode == VisualizationModeShadingModel || Mode == VisualizationModeWireframe ||
           Mode == VisualizationModeMeshLod || Mode == VisualizationModeSceneDepth ||
           Mode == VisualizationModeMotionVectors || Mode == VisualizationModeLightComplexity ||
           Mode == VisualizationModeScreenReflections;
}

public static const uint PartRoleNone = 0u;
public static const uint PartRoleFace = 1u;
public static const uint PartRoleSkin = 2u;
public static const uint PartRoleHair = 3u;
public static const uint PartRoleEye = 4u;
public static const uint PartRoleBrow = 5u;
public static const uint PartRoleCloth = 6u;
public static const uint PartRoleMetal = 7u;

public static const uint ToonFlagDisableOutline = 1u;
public static const uint ToonFlagHasShadeColor = 2u;
public static const uint ToonFlagDisableSeeThrough = 4u;
public static const uint ToonFlagEyeParallax = 8u;
public static const uint ToonFlagFabricSheen = 16u;
public static const uint ToonFlagFaceFeatureMap = 32u;

public static const uint InstanceFlagCastShadow = 1u;
public static const uint InstanceFlagHasExtra = 2u;
public static const uint InstanceFlagColor0 = 4u;
public static const uint InstanceFlagUv1 = 8u;
public static const uint InstanceFlagOverrideShading = 16u;
public static const uint InstanceOverrideModelShift = 5u;
public static const uint InstanceOverrideModelMask = 3u;
public static const uint InstanceFlagDoubleSided = 128u;
public static const uint InstanceFlagDeformed = 256u;
public static const uint InstanceFlagAlphaBlend = 1024u;
public static const uint InstanceFlagHairStencil = 2048u;
public static const uint InstanceFlagParticle = 4096u;
public static const uint InstanceFlagOutline = 8192u;
public static const uint InstanceFlagOutlineNormal = 16384u;
public static const uint InstanceLodLevelShift = 15u;
public static const uint InstanceLodLevelMask = 3u;
public static const uint InstanceFlagCustomShader = 131072u;
public static const uint InstanceFlagToon = 262144u;
public static const uint InstanceFlagLightSource = 524288u;
// Shadow maps need its fragment shader: it has holes, or its character goes into the caster map.
public static const uint InstanceFlagShadedCaster = 1048576u;
// The CPU draws these one by one, so the GPU culling leaves them out of every view a camera sees.
public static const uint InstanceFlagsDrawnOneByOne = InstanceFlagAlphaBlend | InstanceFlagCustomShader;

public static const uint MaterialFlagAlphaMask = 1u;
public static const uint MaterialFlagDoubleSided = 2u;
public static const uint MaterialFlagAlphaBlend = 4u;
public static const uint MaterialFlagWorldGrid = 8u;

public static const uint CheckerSquaresPerUv = 8u;
public static const uint WorldPatternPeriodM = 1024u;

// What the prepass keeps of a surface. The alpha holds the roughness, plus 2 for a mesh that a light shines from and
// negative for glass, whose reflections are traced at any roughness. A clear coat stores its own normal and roughness.
public struct PrepassSurface {
    public float3 Normal;
    public float Roughness;
    public bool IsLightSource;
    public bool IsGlass;

    public float4 Pack() {
        if (IsGlass) {
            return float4(Normal, -max(Roughness, 1e-3));
        }
        return float4(Normal, IsLightSource ? Roughness + LightSourceOffset : Roughness);
    }

    public static PrepassSurface Unpack(float4 Stored) {
        PrepassSurface Surface;
        Surface.Normal = Stored.xyz;
        Surface.IsGlass = Stored.a < 0.0;
        Surface.IsLightSource = Stored.a >= LightSourceOffset;
        Surface.Roughness = Surface.IsLightSource ? Stored.a - LightSourceOffset : abs(Stored.a);
        return Surface;
    }

    static const float LightSourceOffset = 2.0;
};

public extension GpuMaterialData {
    public float GetMetallicFactor() { return PbrFactors.x; }
    public float GetRoughnessFactor() { return PbrFactors.y; }
    public float GetOcclusionStrength() { return PbrFactors.z; }
    public float GetAlphaCutoff() { return PbrFactors.w; }
    public float GetOutlineWidthScale() { return ToonParams.x; }
    public float GetRimScale() { return ToonParams.y; }
    public float GetSpecularScale() { return ToonParams.z; }
    public float GetShadowScale() { return ToonParams.w; }
    public float GetShadingShift() { return CustomParams.x; }
    public float GetClearcoatFactor() { return ClearcoatAndRelief.x; }
    public float GetClearcoatRoughness() { return ClearcoatAndRelief.y; }
    public float GetReliefDepthM() { return ClearcoatAndRelief.z; }
}

// Smaller mips average leaves and gaps into a grey under the cutoff, so far plants would thin out until they vanish.
// Cloth keeps its edge: beside it the texture often holds a color that is not meant to be seen.
public bool IsCutOut(GpuMaterialData Material, Sampler2D Albedo, float2 Uv, float Alpha) {
    static const float LeafGainPerMip = 0.25;
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) == 0u) {
        return false;
    }
    const float Gain =
        Material.Translucency > 0.0 ? 1.0 + LeafGainPerMip * Albedo.CalculateLevelOfDetail(Uv) : 1.0;
    return Alpha * Gain < Material.GetAlphaCutoff();
}

public extension GpuInstanceData {
    public uint GetShadowCharacter() { return uint(FaceForward.w + 0.5); }
}

public extension GpuSceneGlobals {
    public float GetFarSideShadowRatio() { return ToonIndirectRangeAndOutline.z; }
    public float GetFaceSdfSoftness() { return ToonFaceParams.x; }
    public float GetFaceSphericalNormalBlend() { return ToonFaceParams.y; }
    public float GetFaceNoseLineStrength() { return ToonFaceParams.z; }
    public float GetEyeAlwaysLitRatio() { return ToonFaceParams.w; }
    public float GetSeeThroughMaxDepthM() { return ToonSeeThroughParams.x; }
    public float GetSeeThroughHorizontalCosSpan() { return ToonSeeThroughParams.y; }
    public float GetSeeThroughVerticalCosSpan() { return ToonSeeThroughParams.z; }
    public float GetLocalValueKeep() { return ToonSeeThroughParams.w; }
    public float GetFabricSheenStrength() { return ToonFabricParams.x; }
    public float GetFabricRimDarkening() { return ToonFabricParams.y; }
}

public struct GpuExtraVertex {
    public uint Color0Rgba8;
    public float2 Uv1;
    public uint CustomFlags;
};

public struct GpuIndirectDrawCommand {
    public uint IndexCount;
    public uint InstanceCount;
    public uint FirstIndex;
    public int VertexOffset;
    public uint FirstInstance;
};

public bool IsSpotLocalLight(GpuLocalLight Light) {
    return Light.RadianceAndType.w == LocalLightSpot || Light.RadianceAndType.w == LocalLightSpotBeam;
}

// The light comes out of a mesh in the scene, so the mesh neither blocks it nor lights surfaces a second time.
public bool HasSourceMesh(GpuLocalLight Light) {
    return Light.RectSizeAndSource.w > 0.0;
}

public bool IsRectLocalLight(GpuLocalLight Light) {
    return Light.RadianceAndType.w == LocalLightRect;
}

public uint SelectLocalShadowTile(GpuLocalLight Light, float3 P, uint LocalShadowCount) {
    float FirstTile = Light.SpotParams.w;
    if (FirstTile < 0.0 || LocalShadowCount == 0u) {
        return 0xFFFFFFFFu;
    }
    uint Tile = uint(FirstTile + 0.5);
    if (!IsSpotLocalLight(Light)) {
        float3 D = P - Light.PositionAndRange.xyz;
        float3 A = abs(D);
        uint Face;
        if (A.x >= A.y && A.x >= A.z) {
            Face = (D.x >= 0.0) ? 0u : 1u;
        } else if (A.y >= A.z) {
            Face = (D.y >= 0.0) ? 2u : 3u;
        } else {
            Face = (D.z >= 0.0) ? 4u : 5u;
        }
        Tile += Face;
    }
    return (Tile < LocalShadowCount) ? Tile : 0xFFFFFFFFu;
}

public float LocalShadowTangentHalfFov(GpuLocalLight Light, float TileTexels) {
    if (!IsSpotLocalLight(Light)) {
        return 1.0 + 2.0 * PointShadowGuardTexels / max(TileTexels, 8.0);
    }
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 1.0);
    return sqrt(max(1.0 - CosOuter * CosOuter, 0.0)) / CosOuter;
}

public float2 SurfaceUv(GpuSceneGlobals Globals, GpuMaterialData Material, float2 MeshUv, float3 CameraRelativePosition,
                        float3 WorldNormal) {
    if ((Material.MaterialFlags & MaterialFlagWorldGrid) == 0u) {
        return MeshUv;
    }
    float3 WrappedWorldPosition = CameraRelativePosition + Globals.PatternOriginAndTime.xyz;
    float3 Facing = abs(WorldNormal);
    float2 PlaneM = float2(-WrappedWorldPosition.x, -WrappedWorldPosition.y);
    if (Facing.y >= Facing.x && Facing.y >= Facing.z) {
        PlaneM = float2(-WrappedWorldPosition.x, WrappedWorldPosition.z);
    } else if (Facing.x >= Facing.z) {
        PlaneM = float2(WrappedWorldPosition.z, -WrappedWorldPosition.y);
    }
    return PlaneM / float(CheckerSquaresPerUv);
}

public float3 DecodeOctahedralNormal(uint Packed) {
    float2 Oct = float2(float(Packed & 0xFFFFu), float((Packed >> 16u) & 0xFFFFu)) / 65535.0 * 2.0 - 1.0;
    float3 N = float3(Oct.x, Oct.y, 1.0 - abs(Oct.x) - abs(Oct.y));
    float Fold = max(-N.z, 0.0);
    N.x += (N.x >= 0.0) ? -Fold : Fold;
    N.y += (N.y >= 0.0) ? -Fold : Fold;
    return normalize(N);
}

public uint EncodeOctahedralNormal(float3 Normal) {
    float3 N = Normal / max(abs(Normal.x) + abs(Normal.y) + abs(Normal.z), 1e-8);
    float2 Oct = N.xy;
    if (N.z < 0.0) {
        Oct = float2((1.0 - abs(N.y)) * (N.x >= 0.0 ? 1.0 : -1.0), (1.0 - abs(N.x)) * (N.y >= 0.0 ? 1.0 : -1.0));
    }
    const uint2 Packed = uint2(round(saturate(Oct * 0.5 + 0.5) * 65535.0));
    return Packed.x | (Packed.y << 16u);
}

public float LinearizeViewDepth(float DeviceDepth, float NearPlane, float FarPlane, bool Orthographic) {
    if (Orthographic) {
        return NearPlane + DeviceDepth * (FarPlane - NearPlane);
    }
    return (NearPlane * FarPlane) / max(FarPlane - DeviceDepth * (FarPlane - NearPlane), 1e-6);
}

public float LinearizeSceneDepth(GpuSceneGlobals Globals, float DeviceDepth) {
    return LinearizeViewDepth(DeviceDepth, Globals.CameraParams.x, Globals.CameraParams.y,
                              Globals.CameraOrthographic != 0u);
}

public float2 SceneViewHalfExtentAt(GpuSceneGlobals Globals, float Depth) {
    if (Globals.CameraOrthographic != 0u) {
        float HalfHeight = Globals.CameraOrthographicHalfHeight;
        return float2(HalfHeight * Globals.CameraParams.w, HalfHeight);
    }
    return float2(Globals.CameraParams.z * Globals.CameraParams.w, Globals.CameraParams.z) * Depth;
}

// White highlights turn dark colored hair gray, so a highlight takes half of the surface's hue.
public float3 ToonHighlightTint(float3 BaseColor) {
    const float Peak = max(BaseColor.r, max(BaseColor.g, BaseColor.b));
    return lerp(float3(1.0, 1.0, 1.0), BaseColor / max(Peak, 1e-3), 0.5);
}

public float3 ToonRgbToHsv(float3 C) {
    float MaxC = max(C.r, max(C.g, C.b));
    float MinC = min(C.r, min(C.g, C.b));
    float Delta = MaxC - MinC;
    float Hue = 0.0;
    if (Delta > 1e-6) {
        if (MaxC == C.r) {
            Hue = (C.g - C.b) / Delta;
        } else if (MaxC == C.g) {
            Hue = 2.0 + (C.b - C.r) / Delta;
        } else {
            Hue = 4.0 + (C.r - C.g) / Delta;
        }
        Hue = frac(Hue / 6.0);
    }
    float Saturation = MaxC > 1e-6 ? Delta / MaxC : 0.0;
    return float3(Hue, Saturation, MaxC);
}

public float3 ToonHsvToRgb(float3 Hsv) {
    float3 K = saturate(abs(frac(Hsv.x + float3(0.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
    return Hsv.z * lerp(float3(1.0, 1.0, 1.0), K, Hsv.y);
}

// Turns object directions and normals into the space of a model matrix. Normals keep pointing out of a mirrored object.
public struct DirectionTransform {
    float3 Columns[3];
    float3 NormalColumns[3];
    public float MirrorSign;

    public __init(float4x4 Model) {
        for (uint Column = 0u; Column < 3u; ++Column) {
            Columns[Column] = float3(Model[0][Column], Model[1][Column], Model[2][Column]);
        }
        float3 Cofactor0 = cross(Columns[1], Columns[2]);
        MirrorSign = dot(Columns[0], Cofactor0) < 0.0 ? -1.0 : 1.0;
        NormalColumns[0] = Cofactor0 * MirrorSign;
        NormalColumns[1] = cross(Columns[2], Columns[0]) * MirrorSign;
        NormalColumns[2] = cross(Columns[0], Columns[1]) * MirrorSign;
    }

    // Not normalized.
    public float3 TransformDirection(float3 Direction) {
        return Columns[0] * Direction.x + Columns[1] * Direction.y + Columns[2] * Direction.z;
    }

    // Not normalized.
    public float3 TransformNormal(float3 Normal) {
        return NormalColumns[0] * Normal.x + NormalColumns[1] * Normal.y + NormalColumns[2] * Normal.z;
    }
};

public float4 UnpackRgba8Unorm(uint Packed) {
    return float4(
        float((Packed >> 0u) & 0xFFu) / 255.0,
        float((Packed >> 8u) & 0xFFu) / 255.0,
        float((Packed >> 16u) & 0xFFu) / 255.0,
        float((Packed >> 24u) & 0xFFu) / 255.0);
}

// The roughness 1 level of the baked reflection cubes.
public static const float PrefilteredCubeMaxLod = 4.0;

public float DistributionGgx(float NdotH, float Roughness) {
    float A = Roughness * Roughness;
    float A2 = A * A;
    float Denom = (NdotH * NdotH) * (A2 - 1.0) + 1.0;
    return A2 / (Pi * Denom * Denom);
}

// The scene is drawn into 16-bit floats, where a brighter color becomes infinite and TAA draws it black. The highlight
// of a lamp on a mirror is that bright.
public float3 LimitToSceneColorRange(float3 Hdr) {
    const float Limit = 65504.0;
    return Hdr * (Limit / max(Limit, max(Hdr.r, max(Hdr.g, Hdr.b))));
}

public float VisibilitySmithGgxCorrelated(float NdotV, float NdotL, float Roughness) {
    float A2 = Roughness * Roughness;
    A2 = A2 * A2;
    float Ggv = NdotL * sqrt(max(NdotV * NdotV * (1.0 - A2) + A2, 1e-6));
    float Ggl = NdotV * sqrt(max(NdotL * NdotL * (1.0 - A2) + A2, 1e-6));
    return 0.5 / max(Ggv + Ggl, 1e-6);
}

public float3 FresnelSchlick(float CosTheta, float3 F0) {
    return F0 + (1.0 - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

public float3 FresnelSchlick(float CosTheta, float3 F0, float F90) {
    return F0 + (F90 - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

public float ClearcoatFresnel(float CosTheta, float ClearcoatFactor) {
    return (0.04 + 0.96 * pow(saturate(1.0 - CosTheta), 5.0)) * ClearcoatFactor;
}

public float3 FresnelSchlickRoughness(float CosTheta, float3 F0, float Roughness) {
    float3 MaxSpecular = max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0);
    return F0 + (MaxSpecular - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

public struct PbrSurface {
    public float3 N;
    // Without the normal map; the clear coat lies on it.
    public float3 GeomN;
    public float BumpAlphaSquared;
    public float3 V;
    public float NdotV;
    public float3 DiffuseAlbedo;
    public float3 F0;
    public float F90;
    public float Roughness;
    public float3 EnergyCompensation;
    public float ClearcoatFactor;
    public float ClearcoatRoughness;
    public float ClearcoatNdotV;
    // The part of the base and the coat highlight that reflections do not already show.
    public float HighlightShare;
    public float ClearcoatHighlightShare;
};

public float3 ComputeEnergyCompensation(float3 F0, float2 EnvironmentBrdf) {
    float SingleScatteringEnergy = max(EnvironmentBrdf.x + EnvironmentBrdf.y, 1e-3);
    return 1.0 + F0 * (1.0 / SingleScatteringEnergy - 1.0);
}

// The squared roughness of the bumps around one that leans from GeomN to N.
public float ComputeBumpAlphaSquared(float3 GeomN, float3 N) {
    const float CosLean = clamp(dot(GeomN, N), 1e-3, 1.0);
    return saturate(0.125 / (CosLean * CosLean) - 0.125);
}

// How much of a light reaches the slope of a normal map's bump past the bumps beside it. Without it a light level with
// the surface, or behind it, lights every bump that leans toward it (Conty Estevez et al. 2019, "A Microfacet-Based
// Shadowing Function to Solve the Bump Terminator Problem").
public float EvaluateBumpShadowing(PbrSurface Surface, float3 L) {
    const float CosLight = dot(Surface.GeomN, L);
    if (CosLight <= 0.0) {
        return 0.0;
    }
    const float CosSquared = CosLight * CosLight;
    return 2.0 * CosLight / (CosLight + sqrt(CosSquared + Surface.BumpAlphaSquared * saturate(1.0 - CosSquared)));
}

public float3 EvaluatePbrDirectLight(PbrSurface Surface, float3 L, float3 Radiance) {
    float NdotL = saturate(dot(Surface.N, L));
    if (NdotL <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float3 H = normalize(Surface.V + L);
    float NdotH = saturate(dot(Surface.N, H));
    float VdotH = saturate(dot(Surface.V, H));
    float D = DistributionGgx(NdotH, Surface.Roughness);
    float Visibility = VisibilitySmithGgxCorrelated(Surface.NdotV, NdotL, Surface.Roughness);
    float3 F = FresnelSchlick(VdotH, Surface.F0, Surface.F90);
    float3 Kd = 1.0 - F;
    float3 Highlight = D * Visibility * F * Surface.EnergyCompensation * Surface.HighlightShare;
    float3 Base = (Kd * (Surface.DiffuseAlbedo / Pi) + Highlight) *
                  (NdotL * EvaluateBumpShadowing(Surface, L));
    if (Surface.ClearcoatFactor <= 0.0) {
        return Base * Radiance;
    }
    float CoatNdotL = saturate(dot(Surface.GeomN, L));
    float CoatNdotH = saturate(dot(Surface.GeomN, H));
    float Fc = ClearcoatFresnel(VdotH, Surface.ClearcoatFactor);
    float CoatD = DistributionGgx(CoatNdotH, Surface.ClearcoatRoughness);
    float CoatVisibility =
        VisibilitySmithGgxCorrelated(Surface.ClearcoatNdotV, CoatNdotL, Surface.ClearcoatRoughness);
    return (Base * (1.0 - Fc) + CoatD * CoatVisibility * Fc * CoatNdotL * Surface.ClearcoatHighlightShare) * Radiance;
}

// Keeps the few very bright texels of a sky texture from showing as dots. The atmosphere has none.
public float3 LargestSkyRadiance(uint SkyTableBindless, float InTexture) {
    const float Largest = (SkyTableBindless != 0xFFFFFFFFu) ? 65504.0 : InTexture;
    return float3(Largest, Largest, Largest);
}

public float3 EvaluateAnalyticalSky(float3 Direction, float3 SunDirection, bool SunLit,
                                    float3 ZenithColor, float3 HorizonColor, float3 GroundColor) {
    float3 V = normalize(Direction);
    float3 L = normalize(SunDirection);
    float UpFactor = saturate(V.y);
    float3 SkyGrad = lerp(HorizonColor, ZenithColor, pow(UpFactor, 0.65));

    float SunCos = max(dot(V, L), 0.0);
    float3 MieGlow = SunLit
        ? float3(1.0, 0.86, 0.66) * (pow(SunCos, 12.0) * 0.35 + pow(SunCos, 256.0) * 2.5)
        : float3(0.0, 0.0, 0.0);
    float3 Upper = SkyGrad + MieGlow * smoothstep(-0.08, 0.05, V.y);

    float DownFactor = saturate(-V.y);
    float3 Lower = lerp(HorizonColor * 0.65, GroundColor, pow(DownFactor, 0.45));
    return (V.y >= 0.0) ? Upper : lerp(Upper, Lower, smoothstep(0.0, 0.12, DownFactor));
}

public float3 CubeFaceUvToDirection(uint FaceIndex, float2 Uv) {
    float U = Uv.x * 2.0 - 1.0;
    float V = Uv.y * 2.0 - 1.0;
    if (FaceIndex == 0u) {
        return normalize(float3(1.0, -V, -U));
    }
    if (FaceIndex == 1u) {
        return normalize(float3(-1.0, -V, U));
    }
    if (FaceIndex == 2u) {
        return normalize(float3(U, 1.0, V));
    }
    if (FaceIndex == 3u) {
        return normalize(float3(U, -1.0, -V));
    }
    if (FaceIndex == 4u) {
        return normalize(float3(U, -V, 1.0));
    }
    return normalize(float3(-U, -V, -1.0));
}

// Two unit directions across a unit axis, for particles laid out around their effect's forward.
public void AcrossAxis(float3 Axis, out float3 Tangent, out float3 Bitangent) {
    float3 Helper = abs(Axis.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(-1.0, 0.0, 0.0);
    Tangent = normalize(cross(Helper, Axis));
    Bitangent = cross(Axis, Tangent);
}
