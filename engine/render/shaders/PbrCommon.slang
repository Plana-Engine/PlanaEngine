module PbrCommon;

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
public static const uint InstanceFlagHasSkinning = 256u;
public static const uint InstanceFlagHasMorph = 512u;
public static const uint InstanceFlagAlphaBlend = 1024u;
public static const uint InstanceFlagHairStencil = 2048u;
public static const uint InstanceFlagParticle = 4096u;
public static const uint InstanceFlagOutline = 8192u;
public static const uint InstanceFlagOutlineNormal = 16384u;
public static const uint InstanceLodLevelShift = 15u;
public static const uint InstanceLodLevelMask = 3u;
public static const uint InstanceFlagCustomShader = 131072u;
public static const uint InstanceFlagToon = 262144u;

public static const uint MaterialFlagAlphaMask = 1u;
public static const uint MaterialFlagDoubleSided = 2u;
public static const uint MaterialFlagAlphaBlend = 4u;
public static const uint MaterialFlagWorldGrid = 8u;

public static const uint CheckerSquaresPerUv = 8u;
public static const uint WorldPatternPeriodM = 1024u;

public struct GpuMaterialData {
    public float4 BaseColorFactor;
    public float4 EmissiveAndNormalScale;
    public float4 PbrFactors;
    public uint AlbedoBindlessIndex;
    public uint NormalBindlessIndex;
    public uint OrmBindlessIndex;
    public uint EmissiveBindlessIndex;
    public uint CustomBindlessIndex;
    public uint ShadingModel;
    public uint MaterialFlags;
    public uint PartRole;
    public float4 CustomParams;
    public float4 ToonParams;
    public float4 ShadeColorFactor;
    public float4 OutlineColor;
    public uint RampBindlessIndex;
    public uint FaceSdfBindlessIndex;
    public uint MatCapBindlessIndex;
    public uint ToonFlags;
    public float4 DielectricSpecular;
    public float4 ClearcoatParams;
    public uint DetailNormalBindlessIndex;
    public float DetailUvScale;
    public float DetailNormalScale;
    public uint ToonControlBindlessIndex;

    public float GetMetallicFactor() { return PbrFactors.x; }
    public float GetRoughnessFactor() { return PbrFactors.y; }
    public float GetOcclusionStrength() { return PbrFactors.z; }
    public float GetAlphaCutoff() { return PbrFactors.w; }
    public float GetOutlineWidthScale() { return ToonParams.x; }
    public float GetRimScale() { return ToonParams.y; }
    public float GetSpecularScale() { return ToonParams.z; }
    public float GetShadowScale() { return ToonParams.w; }
    public float GetShadingShift() { return CustomParams.x; }
    public float GetClearcoatFactor() { return ClearcoatParams.x; }
    public float GetClearcoatRoughness() { return ClearcoatParams.y; }
};

public struct GpuInstanceData {
    public float4x4 CameraRelativeModel;
    public float4x4 PreviousCameraRelativeModel;
    public float4 BoundingSphere;
    public float4 TintColor;
    public uint FirstIndex;
    public uint IndexCount;
    public int BaseVertex;
    public uint MaterialIndex;
    public float2 UvScale;
    public uint Flags;
    public uint ExtraVertexBase;
    public uint SkinVertexBase;
    public uint BonePaletteOffset;
    public uint PreviousBonePaletteOffset;
    public uint BoneCount;
    public uint MorphDeltaBase;
    public uint MorphVertexStride;
    public uint ActiveMorphOffset;
    public uint ActiveMorphCount;
    public float4 FaceCenterAndRadius;
    public float4 FaceForward; // w: this frame's character id, 0 for none
    public float4 FaceRight;
    public float4 ShaderParams;

    public uint GetShadowCharacter() { return uint(FaceForward.w + 0.5); }
};

public struct GpuExtraVertex {
    public uint Color0Rgba8;
    public float2 Uv1;
    public uint CustomFlags;
};

public struct GpuSkinVertex {
    public uint Joints01;
    public uint Joints23;
    public uint Weights01;
    public uint Weights23;
};

public struct GpuMorphDeltaVertex {
    public float3 DeltaPosition;
    public float Pad0;
    public float3 DeltaNormal;
    public float Pad1;
};

public struct GpuActiveMorphChannel {
    public uint TargetIndex;
    public float Weight;
    public float PreviousWeight;
    public uint Reserved;
};

public struct GpuIndirectDrawCommand {
    public uint IndexCount;
    public uint InstanceCount;
    public uint FirstIndex;
    public int VertexOffset;
    public uint FirstInstance;
};

public struct GpuSceneGlobals {
    public float4x4 CameraRelativeViewProj;
    public float4x4 UnjitteredViewProj;
    public float4x4 PreviousUnjitteredViewProj;
    public float4x4 InverseViewProj;
    public float4x4 CascadeViewProj[4];
    public float4 CascadeSplitsViewZ;
    public float4 SunDirectionAndIntensity;
    public float4 SunColorAndIblIntensity;
    public float4 SkyHorizonColor;
    public float4 SkyZenithColor;
    public float4 GroundAlbedoColor;
    public uint IrradianceCubeBindless;
    public uint PrefilteredCubeBindless;
    public uint SkyCubeBindless;
    public uint BrdfLutBindless;
    public uint ShadowArrayBindless;
    public uint CascadeCount;
    public uint ExtraVertexBufferBindless;
    public uint MaterialBufferBindless;
    public float ShadowNormalBias;
    public float ShadowPcfRadius;
    public uint VisualizationMode;
    public uint SkinVertexBufferBindless;
    public uint BonePaletteBufferBindless;
    public uint MorphDeltaBufferBindless;
    public uint ActiveMorphBufferBindless;
    public uint ScreenOcclusionBindless;

    public float4x4 CameraRelativeView;
    public float4 ViewportSizeAndInverse;
    public float4 CameraParams;
    public float4 ToonLightParams;
    public float4 ToonSssTintAndStrength;
    public float4 ToonRimColorAndStrength;
    public float4 ToonRimParams;
    public float4 ToonFaceParams;
    public float4 ToonHairShadowParams;
    public float4 ToonHairSpecularParams;
    public float4 ToonHairSpecularParams2;
    public float4 ToonEyeParams;
    public float4 ToonSpecularParams;
    public float4 ToonOutlineParams;
    public float4 ToonOutlineColorAndBias;
    public uint ToonRampAtlasBindless;
    public uint ToonMatCapBindless;
    public uint PrepassDepthBindless;
    public float ToonScreenAoStrength;

    public uint LocalLightBufferBindless;
    public uint ClusterGridBindless;
    public uint ClusterLightIndexBindless;
    public uint LocalLightCount;
    public uint ClusterTilesX;
    public uint ClusterTilesY;
    public uint ClusterSlices;
    public uint ToonKeyLightIndex;
    public float4 ClusterZParams;

    public uint LocalShadowBufferBindless;
    public uint LocalShadowAtlasBindless;
    public uint LocalShadowCount;
    public float LocalShadowAtlasTexel;

    public float4 ToonIndirectParams;
    public float4 ToonIndirectRangeAndOutline;

    public float4 ToonLightLimitParams;
    public float4 ToonCoolTintAndBlend;
    public float4 ToonSeeThroughParams;
    public float4 ToonFabricParams;

    public uint ReflectionProbeBufferBindless;
    public uint ReflectionProbeCount;
    public uint ScreenReflectionBindless;
    public uint ToonHairDepthBindless;
    public float4 ShadingEyePosition;

    public uint FogParamsBindless;
    public uint FogIntegratedBindless;
    public uint CameraOrthographic;
    public float CameraOrthographicHalfHeight;
    public uint DecalBufferBindless;
    public uint DecalClusterGridBindless;
    public uint DecalClusterIndexBindless;
    public uint DecalCount;

    public uint GiVolumeBufferBindless;
    public uint GiVolumeCount;
    public uint GiIrradianceBindless;
    public uint GiDistanceBindless;
    public uint GiProbeStateBindless;
    public float GiSurfaceBias;
    public float LocalShadowFilterScale;
    public uint ExposureBufferBindless;
    public uint CascadeCasterMapBindless[4];
    public uint LocalCasterMapBindless;
    public uint GiIrradianceAtlasBindless;
    public uint GiDistanceAtlasBindless;
    public uint StaticVertexBufferBindless;
    public uint StaticIndexBufferBindless;
    public uint InstanceBufferBindless;
    public uint Reserved0;
    public uint Reserved1;

    public float4 PatternOriginAndTime;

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
};

public struct GpuGiVolume {
    public float4 Origin;
    public float4 Spacing;
    public uint4 CountsAndFirst;
};

public struct GpuOcclusionCullParams {
    public float4 FrustumPlanes[6];
    public float4x4 ViewProj;
    public uint InstanceCount;
    public uint IndirectSliceCapacity;
    public uint DepthPyramidLevelCount;
    public uint Reserved0;
    public float2 DepthSize;
    public uint2 DepthPyramidBaseSize;
    public uint FirstEarlyView;
    public uint FirstLateView;
    public uint2 Reserved1;
    public uint4 DepthPyramidLevelOffsets[4];
};

public struct GpuReflectionProbe {
    public float4 CenterAndBlendDistance;
    public float4 HalfExtentsAndIntensity;
    public uint PrefilteredCubeBindless;
    public uint IrradianceCubeBindless;
    public uint Reserved0;
    public uint Reserved1;
};

public struct GpuLocalLight {
    public float4 PositionAndRange;
    public float4 RadianceAndType;
    public float4 DirectionAndCosOuter;
    public float4 SpotParams;
    public float4 CookieRightAndTexture;
    public float4 IesProfile;
};

public struct GpuDecal {
    public float4 RightAndTexture;
    public float4 Up;
    public float4 Forward;
    public float4 CenterAndWetness;
    public float4 ColorAndOpacity;
    public float4 Params;
};

public struct GpuLocalShadow {
    public float4x4 CameraRelativeViewProj;
    public float4 AtlasRect;
};

public bool IsPointLocalLight(GpuLocalLight Light) {
    return Light.RadianceAndType.w < 0.5;
}

public uint SelectLocalShadowTile(GpuLocalLight Light, float3 P, uint LocalShadowCount) {
    float FirstTile = Light.SpotParams.w;
    if (FirstTile < 0.0 || LocalShadowCount == 0u) {
        return 0xFFFFFFFFu;
    }
    uint Tile = uint(FirstTile + 0.5);
    if (IsPointLocalLight(Light)) {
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
    if (IsPointLocalLight(Light)) {
        return 1.0 + 6.0 / max(TileTexels, 8.0);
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

public void UnpackSkinVertex(GpuSkinVertex Raw, out uint4 OutJoints, out float4 OutWeights) {
    OutJoints = uint4(Raw.Joints01 & 0xFFFFu, (Raw.Joints01 >> 16u) & 0xFFFFu,
                      Raw.Joints23 & 0xFFFFu, (Raw.Joints23 >> 16u) & 0xFFFFu);
    OutWeights = float4(
        float(Raw.Weights01 & 0xFFFFu) / 65535.0,
        float((Raw.Weights01 >> 16u) & 0xFFFFu) / 65535.0,
        float(Raw.Weights23 & 0xFFFFu) / 65535.0,
        float((Raw.Weights23 >> 16u) & 0xFFFFu) / 65535.0);
}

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
    return A2 / max(Pi * Denom * Denom, 1e-6);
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
    public float3 V;
    public float NdotV;
    public float3 DiffuseAlbedo;
    public float3 F0;
    public float F90;
    public float Roughness;
    public float3 EnergyCompensation;
    public float ClearcoatFactor;
    public float ClearcoatRoughness;
    public float3 ClearcoatN;
    public float ClearcoatNdotV;
};

public float3 ComputeEnergyCompensation(float3 F0, float2 EnvironmentBrdf) {
    float SingleScatteringEnergy = max(EnvironmentBrdf.x + EnvironmentBrdf.y, 1e-3);
    return 1.0 + F0 * (1.0 / SingleScatteringEnergy - 1.0);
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
    float3 Base = (Kd * (Surface.DiffuseAlbedo / Pi) + D * Visibility * F * Surface.EnergyCompensation) * NdotL;
    if (Surface.ClearcoatFactor <= 0.0) {
        return Base * Radiance;
    }
    float CoatNdotL = saturate(dot(Surface.ClearcoatN, L));
    float CoatNdotH = saturate(dot(Surface.ClearcoatN, H));
    float Fc = ClearcoatFresnel(VdotH, Surface.ClearcoatFactor);
    float CoatD = DistributionGgx(CoatNdotH, Surface.ClearcoatRoughness);
    float CoatVisibility =
        VisibilitySmithGgxCorrelated(Surface.ClearcoatNdotV, CoatNdotL, Surface.ClearcoatRoughness);
    return (Base * (1.0 - Fc) + CoatD * CoatVisibility * Fc * CoatNdotL) * Radiance;
}

public float3 EvaluateAnalyticalSky(float3 Direction, float3 SunDirection, float3 ZenithColor,
                                    float3 HorizonColor, float3 GroundColor) {
    float3 V = normalize(Direction);
    float3 L = normalize(SunDirection);
    float UpFactor = saturate(V.y);
    float3 SkyGrad = lerp(HorizonColor, ZenithColor, pow(UpFactor, 0.65));

    float SunCos = max(dot(V, L), 0.0);
    float3 MieGlow = float3(1.0, 0.86, 0.66) * (pow(SunCos, 12.0) * 0.35 + pow(SunCos, 256.0) * 2.5);
    float3 Upper = SkyGrad + MieGlow * smoothstep(-0.08, 0.05, V.y);

    float DownFactor = saturate(-V.y);
    float3 Lower = lerp(HorizonColor * 0.65, GroundColor, pow(DownFactor, 0.45));
    return (V.y >= 0.0) ? Upper : lerp(Upper, Lower, smoothstep(0.0, 0.12, DownFactor));
}
