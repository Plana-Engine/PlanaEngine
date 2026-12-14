module PbrCommon;

public static const float Pi = 3.14159265359;

// GpuMaterialData::ShadingModel (asset::ShadingModelId).
public static const uint ShadingModelLitPbr = 0u;
public static const uint ShadingModelUnlit = 1u;
public static const uint ShadingModelToon = 2u;

// GpuSceneGlobals::VisualizationMode (plana::render::interop::VisualizationMode*).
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

// These data modes draw a black sky so only surfaces carry the shown value.
public bool VisualizationModeHidesSky(uint Mode) {
    return Mode == VisualizationModeRoughness || Mode == VisualizationModeMetallic ||
           Mode == VisualizationModeShadingModel || Mode == VisualizationModeWireframe ||
           Mode == VisualizationModeMeshLod || Mode == VisualizationModeSceneDepth ||
           Mode == VisualizationModeMotionVectors || Mode == VisualizationModeLightComplexity ||
           Mode == VisualizationModeScreenReflections;
}

// Toon character part roles (asset::MaterialPartRole) selecting the Toon sub-profile.
public static const uint PartRoleNone = 0u;
public static const uint PartRoleFace = 1u;
public static const uint PartRoleSkin = 2u;
public static const uint PartRoleHair = 3u;
public static const uint PartRoleEye = 4u;
public static const uint PartRoleBrow = 5u;
public static const uint PartRoleCloth = 6u;
public static const uint PartRoleMetal = 7u;

// asset::MaterialToonFlags
public static const uint ToonFlagDisableOutline = 1u;
public static const uint ToonFlagHasShadeColor = 2u;
public static const uint ToonFlagDisableSeeThrough = 4u;
public static const uint ToonFlagEyeParallax = 8u;

// The flag constants below mirror plana/render/ShaderInterop.h (checked by the [render][guardrails] test).
// GpuInstanceData::Flags bits shared by PbrLit / CullInstances / ShadowDepth / SelectionOutline.
public static const uint InstanceFlagCastShadow = 1u;
public static const uint InstanceFlagHasExtra = 2u;
public static const uint InstanceFlagColor0 = 4u;
public static const uint InstanceFlagUv1 = 8u;
public static const uint InstanceFlagOverrideShading = 16u;
// With InstanceFlagOverrideShading set, the shading model is (Flags >> Shift) & Mask.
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
// Bits 15..16 hold the mesh LOD level the renderer picked (MeshLod visualization mode).
public static const uint InstanceLodLevelShift = 15u;
public static const uint InstanceLodLevelMask = 3u;

// GpuMaterialData::MaterialFlags bits.
public static const uint MaterialFlagAlphaMask = 1u;
public static const uint MaterialFlagDoubleSided = 2u;
public static const uint MaterialFlagAlphaBlend = 4u;

// Matches GpuMaterialData in GpuAssetCache.h (208 bytes = 13 * 16B).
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
    public uint Reserved0;
};

// Matches GpuInstanceData in Renderer.cpp (272 bytes = 17 * 16B).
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
};

public struct GpuExtraVertex {
    public uint Color0Rgba8;
    public float2 Uv1;
    public uint CustomFlags;
};

// Matches SkinnedVertexBinary in AssetFormat.h (16 bytes).
public struct GpuSkinVertex {
    public uint Joints01;
    public uint Joints23;
    public uint Weights01;
    public uint Weights23;
};

// Matches MorphDeltaVertexBinary in AssetFormat.h (32 bytes).
public struct GpuMorphDeltaVertex {
    public float3 DeltaPosition;
    public float Pad0;
    public float3 DeltaNormal;
    public float Pad1;
};

// Matches GpuActiveMorphChannel in Renderer.cpp (16 bytes).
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

// Scene-wide PBR / CSM / IBL uniform data stored in a Bindless StorageBuffer (1184 bytes).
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

    // Camera + Toon look block (304 bytes).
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
    // x=ParallaxDepth, y=HighlightStrength, z=HighlightExponent, w=SeeThroughOpacity
    public float4 ToonEyeParams;
    public float4 ToonSpecularParams;          // x=SpecularStrength, y=MatCapStrength
    public float4 ToonOutlineParams;       // x=WidthPixels, y=MaxWidthM, z=FadeStartM, w=FadeEndM
    public float4 ToonOutlineColorAndBias; // rgb=Dark tint, w=DepthBias
    public uint ToonRampAtlasBindless;
    public uint ToonMatCapBindless;
    public uint PrepassDepthBindless;
    public float ToonScreenAoStrength;

    // Clustered local lights block (48 bytes).
    public uint LocalLightBufferBindless;
    public uint ClusterGridBindless;       // uint pairs per cluster: offset, count
    public uint ClusterLightIndexBindless; // uint light indices
    public uint LocalLightCount;
    public uint ClusterTilesX;
    public uint ClusterTilesY;
    public uint ClusterSlices;
    public uint ToonKeyLightIndex;         // 0xFFFFFFFF = Toon key light is the sun
    public float4 ClusterZParams;          // slice = floor(log(viewDepth) * x + y)

    // Spot light shadow atlas block (16 bytes).
    public uint LocalShadowBufferBindless;
    public uint LocalShadowAtlasBindless;  // Sampler2DArrayShadow, layer 0
    public uint LocalShadowCount;
    public float LocalShadowAtlasTexel;    // 1 / atlas resolution

    // Toon character indirect-light + self-shadow block (32 bytes).
    public float4 ToonIndirectParams;      // x=CameraPull, y=HeadSpherical, z=MaxSaturation, w=SkinSaturation
    // x=MinValueRatio, y=MaxValueRatio (indirect value relative to the sky's up/down average), z=SelfShadowSkipM
    public float4 ToonIndirectRangeAndSelfShadow;

    // Toon light limit + rim direction block (16 bytes).
    public float4 ToonLightLimitParams;    // x=LightMax (exposed key+fill, and per local light), y=RimLightFacing

    // Reflection probe block (16 bytes). ReflectionProbeCount == 0 = the sky IBL lights everything.
    public uint ReflectionProbeBufferBindless;
    public uint ReflectionProbeCount;
    // RGBA16F screen-space reflections (ScreenReflections.slang): rgb = reflected radiance, a = confidence, sampled
    // at the pixel's own screen position. 0xFFFFFFFF = off this frame.
    public uint ScreenReflectionBindless;
    public uint ReflectionProbeReserved1;
    // xyz = camera-relative eye position for view vectors: the origin for the main camera, the probe center while
    // a reflection probe is captured.
    public float4 ShadingEyePosition;

    // Volumetric fog block (16 bytes): what transparent surfaces and particles drawn after the fog apply pass read to
    // fog themselves (FogVolume.slang). 0xFFFFFFFF = no fog this frame.
    public uint FogParamsBindless;
    public uint FogIntegratedBindless;
    public uint FogReserved0;
    public uint FogReserved1;
    // Clustered decals (Decals.slang): same cluster grid as the local lights. DecalCount == 0 skips decals.
    public uint DecalBufferBindless;
    public uint DecalClusterGridBindless;
    public uint DecalClusterIndexBindless;
    public uint DecalCount;

    // Realtime probe GI block (32 bytes, ProbeGi.slang). GiVolumeCount == 0 = the sky IBL and reflection probes light
    // diffuse surfaces.
    public uint GiVolumeBufferBindless;
    public uint GiVolumeCount;
    // Per probe: GiIrradianceTexels^2 float4 irradiance texels (E / Pi), GiDistanceTexels^2 float2 distance texels
    // (mean, mean^2), one float4 state (xyz = offset from its grid point in meters, w = 1 once it has light).
    public uint GiIrradianceBindless;
    public uint GiDistanceBindless;
    public uint GiProbeStateBindless;
    public uint GiReserved0;
    public uint GiReserved1;
    public uint GiReserved2;
};

// Matches GpuGiVolume in RendererGpuTypes.h (48 bytes): one GI volume's probe grid, smallest boxes first.
public struct GpuGiVolume {
    public float4 Origin;       // xyz = camera-relative position of probe (0, 0, 0)
    public float4 Spacing;      // xyz = distance between neighboring probes along each axis in meters
    public uint4 CountsAndFirst; // xyz = probes per axis, w = index of probe (0, 0, 0) in the probe buffers
};

// Matches GpuOcclusionCullParams in RendererGpuTypes.h: per-frame inputs of OcclusionCulling.slang.
public struct GpuOcclusionCullParams {
    public float4 FrustumPlanes[6];
    // Unjittered camera-relative view-projection of this frame.
    public float4x4 ViewProj;
    public uint InstanceCount;
    public uint IndirectSliceCapacity;
    public uint DepthPyramidLevelCount;
    public uint Reserved0;
    // Prepass depth size in pixels, and depth pyramid level 0 size in texels.
    public float2 DepthSize;
    public uint2 DepthPyramidBaseSize;
    // x = main single-sided, y = main double-sided, z = late single-sided, w = late double-sided slots.
    public uint4 Slots;
    // Float offset of each depth pyramid level in the depth pyramid buffer (16 levels).
    public uint4 DepthPyramidLevelOffsets[4];
};

// Matches GpuReflectionProbe in RendererGpuTypes.h (48 bytes): an axis-aligned box probe, smallest boxes first.
public struct GpuReflectionProbe {
    public float4 CenterAndBlendDistance;     // xyz = camera-relative box center (= capture point), w = blend (m)
    public float4 HalfExtentsAndIntensity;    // xyz = box half extents (m), w = brightness relative to the sky IBL
    public uint PrefilteredCubeBindless;      // GGX prefiltered radiance, ReflectionProbePrefilterMips mips
    public uint IrradianceCubeBindless;       // cosine-convolved irradiance (E / Pi)
    public uint Reserved0;
    public uint Reserved1;
};

// Matches GpuLocalLight in RendererGpuTypes.h (96 bytes). Positions are camera-relative.
public struct GpuLocalLight {
    public float4 PositionAndRange;
    public float4 RadianceAndType;      // rgb = Color * Intensity, w = 0 point / 1 spot / 2 spot drawn as a beam
    public float4 DirectionAndCosOuter; // xyz = spot direction, w = cos(outer half-angle)
    // x = cos inner, y = 1 / (cosInner - cosOuter), z = volumetric, w = first shadow tile (-1 none)
    public float4 SpotParams;
    // xyz = unit spot right (the cookie's +U axis), w = cookie bindless texture index + 1 (0 = no cookie)
    public float4 CookieRightAndTexture;
    // x = IES profile bindless texture index + 1 (0 = no profile), yzw unused
    public float4 IesProfile;
};

// Matches GpuDecal in RendererGpuTypes.h (96 bytes). Positions are camera-relative; each axis is divided by the box's
// half size along it.
public struct GpuDecal {
    public float4 RightAndTexture; // xyz = +X / half width, w = base color bindless index + 1 (0 = whole box)
    public float4 Up;              // xyz = +Y / half height
    public float4 Forward;         // xyz = projection direction / half depth
    public float4 Center;          // xyz = box center
    public float4 ColorAndOpacity;
    public float4 Params;          // x = roughness, y = roughness blend, z = cos fade start, w = cos fade end
};

// Matches GpuLocalShadow in RendererGpuTypes.h (80 bytes).
public struct GpuLocalShadow {
    public float4x4 CameraRelativeViewProj;
    public float4 AtlasRect; // xy = tile origin, zw = tile size (atlas UV)
};

public bool IsPointLocalLight(GpuLocalLight Light) {
    return Light.RadianceAndType.w < 0.5;
}

// Shadow atlas tile that covers camera-relative position P, or 0xFFFFFFFF when the light has none this frame. A
// spot light has one tile; a point light has six cube faces (+X, -X, +Y, -Y, +Z, -Z, render::LocalShadowPointFaceCount)
// and P picks the face of the dominant axis of the light-to-P vector.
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

// Tangent of a shadow tile's half field of view: the spot cone, or a point light cube face widened by
// PointShadowGuardTexels (3) on each edge (matches Renderer.cpp BuildLocalShadowViewProj).
public float LocalShadowTangentHalfFov(GpuLocalLight Light, float TileTexels) {
    if (IsPointLocalLight(Light)) {
        return 1.0 + 6.0 / max(TileTexels, 8.0);
    }
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 1.0);
    return sqrt(max(1.0 - CosOuter * CosOuter, 0.0)) / CosOuter;
}

// Decodes the 2x unorm16 octahedral smoothed outline normal stored in GpuExtraVertex.CustomFlags.
public float3 DecodeOctahedralNormal(uint Packed) {
    float2 Oct = float2(float(Packed & 0xFFFFu), float((Packed >> 16u) & 0xFFFFu)) / 65535.0 * 2.0 - 1.0;
    float3 N = float3(Oct.x, Oct.y, 1.0 - abs(Oct.x) - abs(Oct.y));
    float Fold = max(-N.z, 0.0);
    N.x += (N.x >= 0.0) ? -Fold : Fold;
    N.y += (N.y >= 0.0) ? -Fold : Fold;
    return normalize(N);
}

// Converts a Vulkan [0, 1] perspective depth sample into positive view-space distance.
public float LinearizeViewDepth(float DeviceDepth, float NearPlane, float FarPlane) {
    return (NearPlane * FarPlane) / max(FarPlane - DeviceDepth * (FarPlane - NearPlane), 1e-6);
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

// Schlick Fresnel with a reflectance at grazing angles below 1 (KHR_materials_specular scales a dielectric's F90).
public float3 FresnelSchlick(float CosTheta, float3 F0, float F90) {
    return F0 + (F90 - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

// The clear coat is a thin dielectric layer of IOR 1.5 (F0 = 0.04), scaled by how much of it covers the surface.
public float ClearcoatFresnel(float CosTheta, float ClearcoatFactor) {
    return (0.04 + 0.96 * pow(saturate(1.0 - CosTheta), 5.0)) * ClearcoatFactor;
}

public float3 FresnelSchlickRoughness(float CosTheta, float3 F0, float Roughness) {
    float3 MaxSpecular = max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0);
    return F0 + (MaxSpecular - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

// A Lit PBR surface at one pixel: everything a light's GGX evaluation needs. Built once per pixel and handed to
// the sun, every local light and the image-based terms, so all of them shade the same surface.
public struct PbrSurface {
    public float3 N;
    public float3 V;
    public float NdotV;
    public float3 DiffuseAlbedo;
    public float3 F0;
    // Reflectance at grazing angles: 1 for metals, the specular factor for dielectrics (KHR_materials_specular).
    public float F90;
    public float Roughness;
    // Single-scattering GGX loses the light that bounces more than once between microfacets, so rough metals come
    // out too dark. 1 + F0 (1 / Ess - 1) adds it back to every specular lobe (Fdez-Aguera 2019 "A Multiple-
    // Scattering Microfacet Model for Real-Time Image-based Lighting"; Filament's energy compensation).
    public float3 EnergyCompensation;
    // KHR_materials_clearcoat: a smooth layer over the base with its own roughness. It follows the geometric normal
    // (the base normal map does not bend it). ClearcoatFactor 0 means no coat.
    public float ClearcoatFactor;
    public float ClearcoatRoughness;
    public float3 ClearcoatN;
    public float ClearcoatNdotV;
};

// The split-sum environment BRDF (x = scale, y = bias of F0) gives Ess = x + y, the share of light that single
// scattering reflects at this view angle and roughness.
public float3 ComputeEnergyCompensation(float3 F0, float2 EnvironmentBrdf) {
    float Ess = max(EnvironmentBrdf.x + EnvironmentBrdf.y, 1e-3);
    return 1.0 + F0 * (1.0 / Ess - 1.0);
}

// One light reaching the surface from direction L (unit) with Radiance (shadow already applied).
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
    // The coat reflects Fc of the light on its own GGX lobe and passes the rest to the base layer (Filament).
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
