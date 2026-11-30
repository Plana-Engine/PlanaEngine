module PbrCommon;

public static const float Pi = 3.14159265359;

// Matches GpuMaterialData in GpuAssetCache.h (80 bytes = 5 * 16B).
public struct GpuMaterialData {
    public float4 BaseColorFactor;
    public float4 EmissiveAndNormalScale;
    public float4 PbrFactors;  // x=Metallic, y=Roughness, z=OcclusionStrength, w=AlphaCutoff
    public uint AlbedoBindlessIndex;
    public uint NormalBindlessIndex;
    public uint OrmBindlessIndex;
    public uint EmissiveBindlessIndex;
    public uint CustomBindlessIndex;
    public uint ShadingModel;  // 0=LitPBR, 1=Unlit, 2=Toon
    public uint MaterialFlags; // bit0=AlphaMask, bit1=DoubleSided, bit2=AlphaBlend
    public float CustomParam0;
};

// Matches GpuInstanceData in Renderer.cpp (224 bytes = 14 * 16B).
public struct GpuInstanceData {
    public float4x4 CameraRelativeModel;
    public float4x4 PrevCameraRelativeModel;
    public float4 BoundingSphere; // xyz=CameraRelativeCenter, w=Radius
    public float4 TintColor;
    public uint FirstIndex;
    public uint IndexCount;
    public int BaseVertex;
    public uint MaterialIndex;
    public float2 UvScale;
    public uint Flags; // bit0=CastShadow, bit1=HasExtra, bit2=Color0, bit3=Uv1, bit4=OverrideShading, bit7=DoubleSided, bit8=HasSkinning, bit9=HasMorph, bit10=AlphaBlend
    public uint ExtraVertexBase;
    public uint SkinVertexBase;
    public uint BonePaletteOffset;
    public uint PrevBonePaletteOffset;
    public uint BoneCount;
    public uint MorphDeltaBase;
    public uint MorphVertexStride;
    public uint ActiveMorphOffset;
    public uint ActiveMorphCount;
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
    public float3 DeltaPos;
    public float Pad0;
    public float3 DeltaNormal;
    public float Pad1;
};

// Matches GpuActiveMorphChannel in Renderer.cpp (16 bytes).
public struct GpuActiveMorphChannel {
    public uint TargetIndex;
    public float Weight;
    public float PrevWeight;
    public uint Reserved;
};

public struct GpuIndirectDrawCmd {
    public uint IndexCount;
    public uint InstanceCount;
    public uint FirstIndex;
    public int VertexOffset;
    public uint FirstInstance;
};

// Scene-wide PBR / CSM / IBL uniform data stored in a Bindless StorageBuffer.
public struct GpuSceneGlobals {
    public float4x4 CameraRelativeViewProj;
    public float4x4 UnjitteredViewProj;
    public float4x4 PrevUnjitteredViewProj;
    public float4x4 InvViewProj;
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
    public uint DebugViewMode;
    public uint SkinVertexBufferBindless;
    public uint BonePaletteBufferBindless;
    public uint MorphDeltaBufferBindless;
    public uint ActiveMorphBufferBindless;
    public uint Reserved3;
};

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

public float3 FresnelSchlickRoughness(float CosTheta, float3 F0, float Roughness) {
    float3 MaxSpec = max(float3(1.0 - Roughness, 1.0 - Roughness, 1.0 - Roughness), F0);
    return F0 + (MaxSpec - F0) * pow(saturate(1.0 - CosTheta), 5.0);
}

public float3 EvaluateAnalyticalSky(float3 Dir, float3 SunDir, float3 ZenithColor,
                                    float3 HorizonColor, float3 GroundColor) {
    float3 V = normalize(Dir);
    float3 L = normalize(SunDir);
    float UpFactor = saturate(V.y);
    float3 SkyGrad = lerp(HorizonColor, ZenithColor, pow(UpFactor, 0.65));

    float SunCos = max(dot(V, L), 0.0);
    float3 MieGlow = float3(1.0, 0.86, 0.66) * (pow(SunCos, 12.0) * 0.35 + pow(SunCos, 256.0) * 2.5);
    float3 Upper = SkyGrad + MieGlow * smoothstep(-0.08, 0.05, V.y);

    float DownFactor = saturate(-V.y);
    float3 Lower = lerp(HorizonColor * 0.65, GroundColor, pow(DownFactor, 0.45));
    return (V.y >= 0.0) ? Upper : lerp(Upper, Lower, smoothstep(0.0, 0.12, DownFactor));
}
