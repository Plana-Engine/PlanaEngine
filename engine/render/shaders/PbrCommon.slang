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

public static const uint MaterialFlagAlphaMask = 1u;
public static const uint MaterialFlagDoubleSided = 2u;
public static const uint MaterialFlagAlphaBlend = 4u;
public static const uint MaterialFlagWorldGrid = 8u;

public static const uint CheckerSquaresPerUv = 8u;
public static const uint WorldPatternPeriodM = 1024u;

public struct GpuMaterialData {
    public float4 BaseColorFactor;
    public float4 EmissiveAndNormalScale;
    public float4 PbrFactors;  // x=Metallic, y=Roughness, z=OcclusionStrength, w=AlphaCutoff
    public uint AlbedoBindlessIndex;
    public uint NormalBindlessIndex;
    public uint OrmBindlessIndex;
    public uint EmissiveBindlessIndex;
    public uint CustomBindlessIndex; // Toon: MToon shade-multiply texture
    public uint ShadingModel;        // ShadingModel*
    public uint MaterialFlags;       // MaterialFlag* bits
    public uint PartRole;            // PartRole* (Toon sub-profile)
    public float4 CustomParams;      // Toon: x=ShadingShift, y=ShadingToony, z=ShadeLuminance
    public float4 ToonParams;        // x=OutlineWidthScale, y=RimScale, z=SpecularScale, w=ShadowScale
    public float4 ShadeColorFactor;  // rgb = MToon shade color (ToonFlagHasShadeColor)
    public float4 OutlineColor;      // rgb = outline tint, a = blend toward tint
    public uint RampBindlessIndex;   // 0xFFFFFFFF = use the global Toon ramp atlas row
    public uint FaceSdfBindlessIndex; // 0xFFFFFFFF = spherical-normal fallback
    public uint MatCapBindlessIndex; // 0xFFFFFFFF = global procedural MatCap
    public uint ToonFlags;
    public float4 DielectricSpecular; // Lit PBR: rgb = dielectric F0, a = dielectric F90
    public float4 ClearcoatParams;    // Lit PBR: x = clearcoat factor, y = clearcoat roughness
    public uint DetailNormalBindlessIndex; // Lit PBR: 0xFFFFFFFF = no detail normal map
    public float DetailUvScale;
    public float DetailNormalScale;
    public uint ToonControlBindlessIndex;  // Toon: 0xFFFFFFFF = neutral per-pixel NPR control
};

public struct GpuInstanceData {
    public float4x4 CameraRelativeModel;
    public float4x4 PreviousCameraRelativeModel;
    public float4 BoundingSphere; // xyz=CameraRelativeCenter, w=Radius
    public float4 TintColor;
    public uint FirstIndex;
    public uint IndexCount;
    public int BaseVertex;
    public uint MaterialIndex;
    public float2 UvScale;
    public uint Flags; // InstanceFlag* bits (bits 5..6 = override shading model)
    public uint ExtraVertexBase;
    public uint SkinVertexBase;
    public uint BonePaletteOffset;
    public uint PreviousBonePaletteOffset;
    public uint BoneCount;
    public uint MorphDeltaBase;
    public uint MorphVertexStride;
    public uint ActiveMorphOffset;
    public uint ActiveMorphCount;
    public float4 FaceCenterAndRadius; // xyz = camera-relative head center, w = radius (0 = no frame)
    public float4 FaceForward;         // xyz = world-space face forward
    public float4 FaceRight;           // xyz = world-space face right
    public float4 ShaderParams;        // per-entity custom shader parameters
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
    public uint VisualizationMode; // VisualizationMode*
    public uint SkinVertexBufferBindless;
    public uint BonePaletteBufferBindless;
    public uint MorphDeltaBufferBindless;
    public uint ActiveMorphBufferBindless;
    public uint ScreenOcclusionBindless;   // r = AO visibility, g = sun contact shadow (0xFFFFFFFF = off)

    public float4x4 CameraRelativeView;
    public float4 ViewportSizeAndInverse;      // x=Width, y=Height, z=1/Width, w=1/Height
    public float4 CameraParams;            // x=Near, y=Far, z=HalfFovSlopeY, w=Aspect
    public float4 ToonLightParams;         // x=DirectScale, y=AmbientScale, z=IblFlatten, w=MinShadowLight
    public float4 ToonSssTintAndStrength;  // rgb=SSS warm tint, w=Strength
    public float4 ToonRimColorAndStrength; // rgb=Rim color, w=Strength
    public float4 ToonRimParams;           // x=WidthPixels, y=DepthThresholdM, z=ShadowSideScale, w=Enabled
    public float4 ToonFaceParams;          // x=SdfSoftness, y=SphericalNormalBlend
    public float4 ToonHairShadowParams;    // x=OffsetPixels, y=Strength, z=MaxDepthM, w=Enabled
    public float4 ToonHairSpecularParams;      // x=Strength, y=Exponent, z=Shift
    public float4 ToonHairSpecularParams2;     // x=Strength, y=Exponent, z=Shift (secondary lobe)
    public float4 ToonEyeParams;
    public float4 ToonSpecularParams;          // x=SpecularStrength, y=MatCapStrength
    public float4 ToonOutlineParams;       // x=WidthPixels, y=MaxWidthM, z=FadeStartM, w=FadeEndM
    public float4 ToonOutlineColorAndBias; // rgb=Dark tint, w=DepthBias
    public uint ToonRampAtlasBindless;
    public uint ToonMatCapBindless;
    public uint PrepassDepthBindless;
    public float ToonScreenAoStrength;

    public uint LocalLightBufferBindless;
    public uint ClusterGridBindless;       // uint pairs per cluster: offset, count
    public uint ClusterLightIndexBindless; // uint light indices
    public uint LocalLightCount;
    public uint ClusterTilesX;
    public uint ClusterTilesY;
    public uint ClusterSlices;
    public uint ToonKeyLightIndex;         // 0xFFFFFFFF = Toon key light is the sun
    public float4 ClusterZParams;          // slice = floor(log(viewDepth) * x + y)

    public uint LocalShadowBufferBindless;
    public uint LocalShadowAtlasBindless;  // Sampler2DArrayShadow, layer 0
    public uint LocalShadowCount;
    public float LocalShadowAtlasTexel;    // 1 / atlas resolution

    public float4 ToonIndirectParams;      // x=CameraPull, y=HeadSpherical, z=MaxSaturation, w=SkinSaturation
    public float4 ToonIndirectRangeAndSelfShadow; // x=MinRatio, y=MaxRatio, z=SelfShadowSkipM, w=OutlineFlattenViewZ

    public float4 ToonLightLimitParams;    // x=LightMax, y=RimLightFacing, z=RimFresnelPower, w=RimDarkStrength
    public float4 ToonCoolTintAndBlend;    // rgb=ShadowCoolTint, w=ShadowCoolBlend
    public float4 ToonSeeThroughParams;    // x=MaxDepthM, y=HorizontalCosSpan, z=VerticalCosSpan, w=LocalValueKeep
    public float4 ToonFabricParams;        // x=FabricSheenStrength, y=FabricRimDarkening

    public uint ReflectionProbeBufferBindless;
    public uint ReflectionProbeCount;
    public uint ScreenReflectionBindless;
    public uint ToonHairDepthBindless;
    public float4 ShadingEyePosition;

    public uint FogParamsBindless;
    public uint FogIntegratedBindless;
    public uint CameraOrthographic;            // 1 = orthographic projection (see ViewShape)
    public float CameraOrthographicHalfHeight; // half the view height in meters (orthographic)
    public uint DecalBufferBindless;
    public uint DecalClusterGridBindless;
    public uint DecalClusterIndexBindless;
    public uint DecalCount;

    public uint GiVolumeBufferBindless;
    public uint GiVolumeCount;
    public uint GiIrradianceBindless;
    public uint GiDistanceBindless;
    public uint GiProbeStateBindless;
    public float GiSurfaceBias;            // GI lookup offset from the surface, as a fraction of the probe spacing
    public float LocalShadowFilterScale;
    public uint GiReserved0;

    public float4 PatternOriginAndTime;    // xyz = world position of the camera-relative origin, wrapped to
                                           // WorldPatternPeriodM per axis; w = elapsed seconds
};

public struct GpuGiVolume {
    public float4 Origin;       // xyz = camera-relative position of probe (0, 0, 0)
    public float4 Spacing;      // xyz = distance between neighboring probes along each axis in meters
    public uint4 CountsAndFirst; // xyz = probes per axis, w = index of probe (0, 0, 0) in the probe buffers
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
    public uint4 Slots;
    public uint4 DepthPyramidLevelOffsets[4];
};

public struct GpuReflectionProbe {
    public float4 CenterAndBlendDistance;     // xyz = camera-relative box center (= capture point), w = blend (m)
    public float4 HalfExtentsAndIntensity;    // xyz = box half extents (m), w = brightness relative to the sky IBL
    public uint PrefilteredCubeBindless;      // GGX prefiltered radiance, ReflectionProbePrefilterMips mips
    public uint IrradianceCubeBindless;       // cosine-convolved irradiance (E / Pi)
    public uint Reserved0;
    public uint Reserved1;
};

public struct GpuLocalLight {
    public float4 PositionAndRange;
    public float4 RadianceAndType;      // rgb = Color * Intensity, w = 0 point / 1 spot / 2 spot drawn as a beam
    public float4 DirectionAndCosOuter; // xyz = spot direction, w = cos(outer half-angle)
    public float4 SpotParams;
    public float4 CookieRightAndTexture;
    public float4 IesProfile;
};

public struct GpuDecal {
    public float4 RightAndTexture; // xyz = +X / half width, w = base color bindless index + 1 (0 = whole box)
    public float4 Up;              // xyz = +Y / half height
    public float4 Forward;         // xyz = projection direction / half depth
    public float4 Center;          // xyz = box center
    public float4 ColorAndOpacity;
    public float4 Params;          // x = roughness, y = roughness blend, z = cos fade start, w = cos fade end
};

public struct GpuLocalShadow {
    public float4x4 CameraRelativeViewProj;
    public float4 AtlasRect; // xy = tile origin, zw = tile size (atlas UV)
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

// Texture coordinates of a surface point before the instance's UV scale: the mesh UV, or for a world-grid material
// (MaterialFlagWorldGrid) the world position on the axis plane the normal faces most, one checker square per meter,
// so the squares keep their size whatever the object's scale. From above, the axes run like the built-in plane's own UV
// (-x, +z), so a centered plane keeps its pattern when it moves from the checker to the grid.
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

// Converts a Vulkan [0, 1] depth sample into positive view-space depth; an orthographic projection stores it linearly.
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

// The view's visible half-size at a view depth: HalfSlope * Depth + HalfOffset (a perspective view has only the
// slope, an orthographic one only the offset; see render::ViewShape).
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
    // Single-scattering GGX loses the light that bounces more than once between microfacets, so rough metals come
    // out too dark. 1 + F0 (1 / Ess - 1) adds it back to every specular lobe (Fdez-Aguera 2019 "A Multiple-
    // Scattering Microfacet Model for Real-Time Image-based Lighting"; Filament's energy compensation).
    public float3 EnergyCompensation;
    public float ClearcoatFactor;
    public float ClearcoatRoughness;
    public float3 ClearcoatN;
    public float ClearcoatNdotV;
};

public float3 ComputeEnergyCompensation(float3 F0, float2 EnvironmentBrdf) {
    float Ess = max(EnvironmentBrdf.x + EnvironmentBrdf.y, 1e-3);
    return 1.0 + F0 * (1.0 / Ess - 1.0);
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
