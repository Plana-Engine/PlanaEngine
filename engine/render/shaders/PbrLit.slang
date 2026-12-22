module PbrLit;

import PbrCommon;
import SurfaceMaterial;

struct PbrPushConstants {
    uint GlobalsBufferBindless;
    uint InstanceBufferBindless;
    uint ExplicitInstanceIndex;
    uint UseExplicitInstance;
    uint PassFlags;
    float PassAlphaScale;
    uint Reserved0;
    uint Reserved1;
};

static const uint PassFlagSeeThrough = 1u;
static const uint PassFlagNoSceneDepth = 2u;
static const uint PassFlagNoScreenSpaceTextures = 4u;
static const uint PassFlagWireframe = 8u;
static const uint PassFlagApplyFog = 16u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSkinVertex> SkinVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> BonePaletteBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMorphDeltaVertex> MorphDeltaBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuActiveMorphChannel> ActiveMorphBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuDecal> DecalBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuReflectionProbe> ReflectionProbeBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float> ExposureBuffers[];
#include "FogVolume.slang"
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<PbrPushConstants> Push;

#include "LocalLighting.slang"
#include "Decals.slang"
#include "ReflectionProbes.slang"
#include "ProbeGi.slang"
#include "ToonShading.slang"

struct PbrVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL0;
    [[vk::location(2)]] float4 Tangent : TANGENT0;
    [[vk::location(3)]] float2 Uv0 : TEXCOORD0;
};

public struct PbrVertexOutput {
    public float4 Position : SV_Position;
    [[vk::location(0)]] public float3 CameraRelativePosition : TEXCOORD0;
    [[vk::location(1)]] public float3 WorldNormal : NORMAL0;
    [[vk::location(2)]] public float4 WorldTangent : TANGENT0;
    [[vk::location(3)]] public float2 Uv0 : TEXCOORD1;
    [[vk::location(4)]] public float2 Uv1 : TEXCOORD2;
    [[vk::location(5)]] public float4 VertexColor : COLOR0;
    [[vk::location(6)]] public float4 CurrentUnjitteredClip : TEXCOORD3;
    [[vk::location(7)]] public float4 PreviousUnjitteredClip : TEXCOORD4;
    [[vk::location(8)]] public nointerpolation uint InstanceIndex : TEXCOORD5;
};

public struct PbrFragmentOutput {
    public float4 HdrColor : SV_Target0;
    public float2 Velocity : SV_Target1;
};

PbrVertexOutput EvaluatePbrVertex(PbrVertexInput Input, uint VertexId, uint InstanceIndex, bool OutlinePass) {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];

    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];

    float3 BasePosition = Input.Position;
    float3 PreviousBasePosition = Input.Position;
    float3 BaseNormal = Input.Normal;

    if ((Instance.Flags & InstanceFlagHasMorph) != 0u && Instance.ActiveMorphCount > 0u &&
        Globals.MorphDeltaBufferBindless != 0xFFFFFFFFu &&
        Globals.ActiveMorphBufferBindless != 0xFFFFFFFFu) {
        for (uint MIndex = 0u; MIndex < Instance.ActiveMorphCount; ++MIndex) {
            GpuActiveMorphChannel Ch =
                ActiveMorphBuffers[NonUniformResourceIndex(Globals.ActiveMorphBufferBindless)]
                                  [Instance.ActiveMorphOffset + MIndex];
            GpuMorphDeltaVertex Delta =
                MorphDeltaBuffers[NonUniformResourceIndex(Globals.MorphDeltaBufferBindless)]
                                 [Instance.MorphDeltaBase + Ch.TargetIndex * Instance.MorphVertexStride +
                                  VertexId];
            BasePosition += Delta.DeltaPosition * Ch.Weight;
            PreviousBasePosition += Delta.DeltaPosition * Ch.PreviousWeight;
            BaseNormal += Delta.DeltaNormal * Ch.Weight;
        }
        if (dot(BaseNormal, BaseNormal) > 1e-12) {
            BaseNormal = normalize(BaseNormal);
        }
    }

    float3 LocalPosition = BasePosition;
    float3 PreviousLocalPosition = PreviousBasePosition;
    float3 SkinCol0 = float3(1.0, 0.0, 0.0);
    float3 SkinCol1 = float3(0.0, 1.0, 0.0);
    float3 SkinCol2 = float3(0.0, 0.0, 1.0);

    if ((Instance.Flags & InstanceFlagHasSkinning) != 0u && Instance.BoneCount > 0u &&
        Globals.SkinVertexBufferBindless != 0xFFFFFFFFu &&
        Globals.BonePaletteBufferBindless != 0xFFFFFFFFu) {
        GpuSkinVertex SkinVertex =
            SkinVertexBuffers[NonUniformResourceIndex(Globals.SkinVertexBufferBindless)]
                             [Instance.SkinVertexBase + VertexId];
        uint4 JIndex;
        float4 JWeight;
        UnpackSkinVertex(SkinVertex, JIndex, JWeight);

        uint MaxJoint = Instance.BoneCount - 1u;
        uint4 ClampedJ = min(JIndex, uint4(MaxJoint, MaxJoint, MaxJoint, MaxJoint));
        uint CurrentBase = Instance.BonePaletteOffset;
        uint PreviousBase = Instance.PreviousBonePaletteOffset;

        float4x4 B0 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][CurrentBase + ClampedJ.x];
        float4x4 B1 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][CurrentBase + ClampedJ.y];
        float4x4 B2 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][CurrentBase + ClampedJ.z];
        float4x4 B3 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][CurrentBase + ClampedJ.w];

        LocalPosition = mul(B0, float4(BasePosition, 1.0)).xyz * JWeight.x +
                   mul(B1, float4(BasePosition, 1.0)).xyz * JWeight.y +
                   mul(B2, float4(BasePosition, 1.0)).xyz * JWeight.z +
                   mul(B3, float4(BasePosition, 1.0)).xyz * JWeight.w;

        SkinCol0 = mul(B0, float4(1.0, 0.0, 0.0, 0.0)).xyz * JWeight.x +
                   mul(B1, float4(1.0, 0.0, 0.0, 0.0)).xyz * JWeight.y +
                   mul(B2, float4(1.0, 0.0, 0.0, 0.0)).xyz * JWeight.z +
                   mul(B3, float4(1.0, 0.0, 0.0, 0.0)).xyz * JWeight.w;
        SkinCol1 = mul(B0, float4(0.0, 1.0, 0.0, 0.0)).xyz * JWeight.x +
                   mul(B1, float4(0.0, 1.0, 0.0, 0.0)).xyz * JWeight.y +
                   mul(B2, float4(0.0, 1.0, 0.0, 0.0)).xyz * JWeight.z +
                   mul(B3, float4(0.0, 1.0, 0.0, 0.0)).xyz * JWeight.w;
        SkinCol2 = mul(B0, float4(0.0, 0.0, 1.0, 0.0)).xyz * JWeight.x +
                   mul(B1, float4(0.0, 0.0, 1.0, 0.0)).xyz * JWeight.y +
                   mul(B2, float4(0.0, 0.0, 1.0, 0.0)).xyz * JWeight.z +
                   mul(B3, float4(0.0, 0.0, 1.0, 0.0)).xyz * JWeight.w;

        float4x4 PB0 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][PreviousBase + ClampedJ.x];
        float4x4 PB1 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][PreviousBase + ClampedJ.y];
        float4x4 PB2 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][PreviousBase + ClampedJ.z];
        float4x4 PB3 =
            BonePaletteBuffers[NonUniformResourceIndex(Globals.BonePaletteBufferBindless)][PreviousBase + ClampedJ.w];

        PreviousLocalPosition = mul(PB0, float4(PreviousBasePosition, 1.0)).xyz * JWeight.x +
                       mul(PB1, float4(PreviousBasePosition, 1.0)).xyz * JWeight.y +
                       mul(PB2, float4(PreviousBasePosition, 1.0)).xyz * JWeight.z +
                       mul(PB3, float4(PreviousBasePosition, 1.0)).xyz * JWeight.w;
    }

    float4 CameraRelativePosition = mul(Instance.CameraRelativeModel, float4(LocalPosition, 1.0));
    float4 PreviousCameraRelativePosition =
        mul(Instance.PreviousCameraRelativeModel, float4(PreviousLocalPosition, 1.0));

    float3 Column0 = mul(Instance.CameraRelativeModel, float4(SkinCol0, 0.0)).xyz;
    float3 Column1 = mul(Instance.CameraRelativeModel, float4(SkinCol1, 0.0)).xyz;
    float3 Column2 = mul(Instance.CameraRelativeModel, float4(SkinCol2, 0.0)).xyz;
    float3 Cof0 = cross(Column1, Column2);
    float3 Cof1 = cross(Column2, Column0);
    float3 Cof2 = cross(Column0, Column1);
    float Determinant = dot(Column0, Cof0);
    float3 RawN = Cof0 * BaseNormal.x + Cof1 * BaseNormal.y + Cof2 * BaseNormal.z;
    float3 N = (dot(RawN, RawN) > 1e-12) ? normalize(RawN) : float3(0.0, 1.0, 0.0);
    float3 RawT = Column0 * Input.Tangent.x + Column1 * Input.Tangent.y + Column2 * Input.Tangent.z;
    float3 T = (dot(RawT, RawT) > 1e-12) ? normalize(RawT) : float3(1.0, 0.0, 0.0);
    float HandednessSign = (Determinant < 0.0) ? -Input.Tangent.w : Input.Tangent.w;

    float4 VColor = float4(1.0, 1.0, 1.0, 1.0);
    float2 Uv1 = Input.Uv0;
    float3 OutlineLocalN = BaseNormal;
    if ((Instance.Flags & InstanceFlagHasExtra) != 0u && Globals.ExtraVertexBufferBindless != 0xFFFFFFFFu) {
        uint LocalVertexIndex = VertexId;
        GpuExtraVertex Extra =
            ExtraVertexBuffers[NonUniformResourceIndex(Globals.ExtraVertexBufferBindless)]
                              [Instance.ExtraVertexBase + LocalVertexIndex];
        if ((Instance.Flags & InstanceFlagColor0) != 0u) {
            VColor = UnpackRgba8Unorm(Extra.Color0Rgba8);
        }
        if ((Instance.Flags & InstanceFlagUv1) != 0u) {
            Uv1 = Extra.Uv1;
        }
        if ((Instance.Flags & InstanceFlagOutlineNormal) != 0u) {
            OutlineLocalN = DecodeOctahedralNormal(Extra.CustomFlags);
        }
    }

    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
    float OutlineDepthBias = 0.0;
    if (OutlinePass) {
        float3 RawOutlineN =
            Cof0 * OutlineLocalN.x + Cof1 * OutlineLocalN.y + Cof2 * OutlineLocalN.z;
        float3 OutlineN = (dot(RawOutlineN, RawOutlineN) > 1e-12) ? normalize(RawOutlineN) : N;

        float FlattenViewZ = saturate(Globals.ToonIndirectRangeAndOutline.w);
        if (FlattenViewZ > 1e-3) {
            float3 ViewRight = Globals.CameraRelativeView[0].xyz;
            float3 ViewUp = Globals.CameraRelativeView[1].xyz;
            float3 ViewBack = Globals.CameraRelativeView[2].xyz;
            float3 ViewOutlineN = float3(dot(ViewRight, OutlineN), dot(ViewUp, OutlineN), dot(ViewBack, OutlineN));
            ViewOutlineN.z = lerp(ViewOutlineN.z, -0.1, FlattenViewZ);
            if (dot(ViewOutlineN, ViewOutlineN) > 1e-8) {
                ViewOutlineN = normalize(ViewOutlineN);
                OutlineN = normalize(ViewRight * ViewOutlineN.x + ViewUp * ViewOutlineN.y + ViewBack * ViewOutlineN.z);
            }
        }

        float4 OutlineParams = Globals.ToonOutlineParams;
        float OutlineViewDepth = max(-mul(Globals.CameraRelativeView, CameraRelativePosition).z, 0.01);
        float PixelWorld =
            2.0 * SceneViewHalfExtentAt(Globals, OutlineViewDepth).y / max(Globals.ViewportSizeAndInverse.y, 1.0);
        float WidthScale = max(Material.GetOutlineWidthScale(), 0.0);
        if ((Instance.Flags & InstanceFlagColor0) != 0u) {
            WidthScale *= VColor.a;
        }
        float Fade = 1.0 - smoothstep(OutlineParams.z, max(OutlineParams.w, OutlineParams.z + 0.01),
                                      OutlineViewDepth);
        float WidthWorld = min(OutlineParams.x * PixelWorld, OutlineParams.y) * WidthScale * Fade;
        CameraRelativePosition.xyz += OutlineN * WidthWorld;
        PreviousCameraRelativePosition.xyz += OutlineN * WidthWorld;
        OutlineDepthBias = Globals.ToonOutlineColorAndBias.w;
    }

    PbrVertexOutput Out;
    Out.Position = mul(Globals.CameraRelativeViewProj, CameraRelativePosition);
    Out.Position.z += OutlineDepthBias * Out.Position.w;
    Out.CameraRelativePosition = CameraRelativePosition.xyz;
    Out.WorldNormal = N;
    Out.WorldTangent = float4(T, HandednessSign);
    Out.Uv0 = SurfaceUv(Globals, Material, Input.Uv0, CameraRelativePosition.xyz, N) * Instance.UvScale;
    Out.Uv1 = SurfaceUv(Globals, Material, Uv1, CameraRelativePosition.xyz, N) * Instance.UvScale;
    Out.VertexColor = VColor * Instance.TintColor;
    Out.CurrentUnjitteredClip = mul(Globals.UnjitteredViewProj, CameraRelativePosition);
    Out.PreviousUnjitteredClip = mul(Globals.PreviousUnjitteredViewProj, PreviousCameraRelativePosition);
    Out.InstanceIndex = InstanceIndex;
    return Out;
}

float3 PartRoleDebugColor(uint Role) {
    if (Role == PartRoleFace) {
        return float3(1.0, 0.75, 0.6);
    } else if (Role == PartRoleSkin) {
        return float3(1.0, 0.4, 0.3);
    } else if (Role == PartRoleHair) {
        return float3(0.6, 0.3, 1.0);
    } else if (Role == PartRoleEye) {
        return float3(0.1, 0.9, 1.0);
    } else if (Role == PartRoleBrow) {
        return float3(1.0, 0.9, 0.1);
    } else if (Role == PartRoleCloth) {
        return float3(0.2, 0.8, 0.3);
    } else if (Role == PartRoleMetal) {
        return float3(0.2, 0.35, 1.0);
    }
    return float3(0.5, 0.5, 0.5);
}

float3 ShadingModelVisualizationColor(uint Model) {
    if (Model == ShadingModelToon) {
        return float3(1.0, 0.55, 0.15);
    } else if (Model == ShadingModelUnlit) {
        return float3(0.15, 0.85, 1.0);
    }
    return float3(0.7, 0.7, 0.7);
}

float3 MeshLodVisualizationColor(uint Lod) {
    if (Lod == 1u) {
        return float3(0.2, 1.0, 0.2);
    } else if (Lod == 2u) {
        return float3(1.0, 0.9, 0.1);
    } else if (Lod >= 3u) {
        return float3(1.0, 0.2, 0.15);
    }
    return float3(1.0, 1.0, 1.0);
}

float3 LightCountVisualizationColor(uint Count) {
    if (Count == 0u) {
        return float3(0.0, 0.0, 0.0);
    } else if (Count == 1u) {
        return float3(0.1, 0.3, 1.0);
    } else if (Count < 4u) {
        return float3(0.1, 0.9, 0.2);
    } else if (Count < 8u) {
        return float3(1.0, 0.85, 0.1);
    }
    return float3(1.0, 0.15, 0.1);
}

float3 MotionVisualizationColor(float2 VelocityPixels) {
    float Length = length(VelocityPixels);
    if (Length < 1e-3) {
        return float3(0.0, 0.0, 0.0);
    }
    float2 Direction = VelocityPixels / Length;
    float3 Hue = saturate(float3(0.5 + 0.5 * Direction.x, 0.5 + 0.5 * Direction.y, 0.5 - 0.5 * Direction.x));
    return Hue * saturate(Length / 32.0);
}

[shader("vertex")]
PbrVertexOutput VertexMain(PbrVertexInput Input,
                           uint VertexId : SV_VertexID,
                           uint InstanceId : SV_InstanceID,
                           uint BaseInstance : SV_StartInstanceLocation) {
    uint InstanceIndex =
        (Push.UseExplicitInstance != 0u) ? Push.ExplicitInstanceIndex : (BaseInstance + InstanceId);
    return EvaluatePbrVertex(Input, VertexId, InstanceIndex, false);
}

[shader("vertex")]
PbrVertexOutput OutlineVertexMain(PbrVertexInput Input,
                                  uint VertexId : SV_VertexID,
                                  uint InstanceId : SV_InstanceID,
                                  uint BaseInstance : SV_StartInstanceLocation) {
    uint InstanceIndex =
        (Push.UseExplicitInstance != 0u) ? Push.ExplicitInstanceIndex : (BaseInstance + InstanceId);
    return EvaluatePbrVertex(Input, VertexId, InstanceIndex, true);
}

float2 SampleScreenOcclusion(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.ScreenOcclusionBindless == 0xFFFFFFFFu || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return float2(1.0, 1.0);
    }
    return BindlessTextures[NonUniformResourceIndex(Globals.ScreenOcclusionBindless)]
        .SampleLevel(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, 0.0)
        .rg;
}

float4 SampleScreenReflection(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.ScreenReflectionBindless == 0xFFFFFFFFu || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float4 Reflection = BindlessTextures[NonUniformResourceIndex(Globals.ScreenReflectionBindless)]
                            .SampleLevel(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, 0.0);
    return float4(max(Reflection.rgb, float3(0.0, 0.0, 0.0)), saturate(Reflection.a));
}

float ComputeSpecularOcclusion(float NdotV, float Ao, float Roughness) {
    return saturate(pow(NdotV + Ao, exp2(-16.0 * Roughness - 1.0)) - 1.0 + Ao);
}

float SampleShadowCascadePcf(GpuSceneGlobals Globals, uint CascadeIndex, float3 CameraRelativePosition,
                             float3 GeomNormal, float3 LightDirection, uint ReceiverCharacter) {
    if (Globals.ShadowArrayBindless == 0xFFFFFFFFu || CascadeIndex >= Globals.CascadeCount) {
        return 1.0;
    }

    float CascadeScale = float(1u << CascadeIndex);
    float3 BiasedPosition =
        CameraRelativePosition + GeomNormal * (Globals.ShadowNormalBias * CascadeScale);
    float4 ShadowClip = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition, 1.0));
    float3 ShadowNdc = ShadowClip.xyz / max(ShadowClip.w, 1e-6);

    float2 ShadowUv = float2(ShadowNdc.x * 0.5 + 0.5, 0.5 - ShadowNdc.y * 0.5);
    if (ShadowUv.x <= 0.002 || ShadowUv.x >= 0.998 || ShadowUv.y <= 0.002 ||
        ShadowUv.y >= 0.998 || ShadowNdc.z < 0.0 || ShadowNdc.z >= 1.0) {
        return 1.0;
    }

    float TexelRadius = Globals.ShadowPcfRadius;
    float4 ClipAlongLight = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition + LightDirection, 1.0));
    float3 Across =
        normalize(cross(LightDirection, (abs(LightDirection.y) < 0.99) ? float3(0.0, 1.0, 0.0)
                                                                         : float3(1.0, 0.0, 0.0)));
    float4 ClipAcross = mul(Globals.CascadeViewProj[CascadeIndex], float4(BiasedPosition + Across, 1.0));
    float DepthPerMeter = abs(ClipAlongLight.z - ShadowClip.z);
    float UvPerMeter = 0.5 * length(ClipAcross.xy - ShadowClip.xy);
    float TexelMeters = (TexelRadius / 1.25) / max(UvPerMeter, 1e-6);
    float NdotL = saturate(dot(GeomNormal, LightDirection));
    float TangentAngle = min(sqrt(max(1.0 - NdotL * NdotL, 0.0)) / max(NdotL, 1e-3), 5.0);
    float SlopeBiasMeters = TexelMeters * (0.5 + 2.0 * TangentAngle);
    float RefDepth = saturate(ShadowNdc.z - SlopeBiasMeters * DepthPerMeter);

    float Sum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 Offset = float2(float(Dx), float(Dy)) * TexelRadius;
            Sum += SampleShadowTap(Globals.ShadowArrayBindless, Globals.CascadeCasterMapBindless[CascadeIndex],
                                   ShadowUv + Offset, float(CascadeIndex), RefDepth, ReceiverCharacter);
        }
    }
    return Sum / 9.0;
}

float EvaluateDirectionalShadow(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 GeomNormal,
                                float3 LightDirection, uint ReceiverCharacter = NoCharacter) {
    if (Globals.ShadowArrayBindless == 0xFFFFFFFFu || Globals.CascadeCount == 0u) {
        return 1.0;
    }

    float ViewDistance = length(CameraRelativePosition);
    uint CascadeIndex = Globals.CascadeCount - 1u;
    if (ViewDistance < Globals.CascadeSplitsViewZ.x) {
        CascadeIndex = 0u;
    } else if (Globals.CascadeCount > 1u && ViewDistance < Globals.CascadeSplitsViewZ.y) {
        CascadeIndex = 1u;
    } else if (Globals.CascadeCount > 2u && ViewDistance < Globals.CascadeSplitsViewZ.z) {
        CascadeIndex = 2u;
    } else if (Globals.CascadeCount > 3u && ViewDistance < Globals.CascadeSplitsViewZ.w) {
        CascadeIndex = 3u;
    } else {
        return 1.0;
    }

    float Shadow = SampleShadowCascadePcf(Globals, CascadeIndex, CameraRelativePosition, GeomNormal, LightDirection,
                                          ReceiverCharacter);

    float SplitEnd = Globals.CascadeSplitsViewZ[CascadeIndex];
    float SplitStart = (CascadeIndex == 0u) ? 0.0 : Globals.CascadeSplitsViewZ[CascadeIndex - 1u];
    float BlendBand = max((SplitEnd - SplitStart) * 0.12, 0.25);
    if (CascadeIndex + 1u < Globals.CascadeCount && (SplitEnd - ViewDistance) < BlendBand) {
        float NextShadow =
            SampleShadowCascadePcf(Globals, CascadeIndex + 1u, CameraRelativePosition, GeomNormal, LightDirection,
                                   ReceiverCharacter);
        float T = saturate((SplitEnd - ViewDistance) / BlendBand);
        Shadow = lerp(NextShadow, Shadow, T);
    }

    return Shadow;
}

struct SurfaceFrame {
    float3 GeomN;
    float3 T;
    float3 B;
};

SurfaceFrame ComputeSurfaceFrame(PbrVertexOutput Input, GpuMaterialData Material, bool IsFrontFace) {
    SurfaceFrame Frame;
    Frame.GeomN = normalize(Input.WorldNormal);
    float FaceSign = 1.0;
    if (!IsFrontFace && (Material.MaterialFlags & MaterialFlagDoubleSided) != 0u) {
        Frame.GeomN = -Frame.GeomN;
        FaceSign = -1.0;
    }

    float3 T = (Input.WorldTangent.xyz * FaceSign) -
               Frame.GeomN * dot(Frame.GeomN, Input.WorldTangent.xyz * FaceSign);
    float TLengthSquared = dot(T, T);
    Frame.T = (TLengthSquared > 1e-6)
                  ? (T * rsqrt(TLengthSquared))
                  : normalize((abs(Frame.GeomN.y) < 0.99) ? cross(float3(0.0, 1.0, 0.0), Frame.GeomN)
                                                          : cross(float3(1.0, 0.0, 0.0), Frame.GeomN));
    Frame.B = cross(Frame.GeomN, Frame.T) * (Input.WorldTangent.w * FaceSign);
    return Frame;
}

float3 DecodeNormalMap(float4 Texel) {
    float2 Xy = Texel.xy * 2.0 - 1.0;
    return float3(Xy, sqrt(saturate(1.0 - dot(Xy, Xy))));
}

float3 SampleShadingNormal(GpuMaterialData Material, SurfaceFrame Frame, float2 Uv) {
    float3 NormalMapSample =
        DecodeNormalMap(BindlessTextures[NonUniformResourceIndex(Material.NormalBindlessIndex)].Sample(Uv));
    NormalMapSample.xy *= Material.EmissiveAndNormalScale.w;
    if (Material.DetailNormalBindlessIndex != 0xFFFFFFFFu) {
        float3 Detail = DecodeNormalMap(BindlessTextures[NonUniformResourceIndex(Material.DetailNormalBindlessIndex)]
                                            .Sample(Uv * Material.DetailUvScale));
        Detail.xy *= Material.DetailNormalScale;
        float3 Base = normalize(NormalMapSample) + float3(0.0, 0.0, 1.0);
        float3 Reoriented = normalize(Detail) * float3(-1.0, -1.0, 1.0);
        NormalMapSample = Base * dot(Base, Reoriented) / Base.z - Reoriented;
    }
    return normalize(Frame.T * NormalMapSample.x + Frame.B * NormalMapSample.y + Frame.GeomN * NormalMapSample.z);
}

float SampleRoughness(GpuMaterialData Material, float2 Uv) {
    float OrmRoughness = BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].Sample(Uv).g;
    return clamp(OrmRoughness * Material.GetRoughnessFactor(), 0.045, 1.0);
}

static const uint NoLocalLight = 0xFFFFFFFFu;

struct ToonKeyLight {
    float3 L;
    float3 Radiance;
    float CastShadow;
    uint LightIndex;
};

ToonKeyLight EvaluateToonKeyLight(GpuSceneGlobals Globals, float3 P, float3 GeomN, uint Character) {
    ToonKeyLight Key;
    Key.L = normalize(Globals.SunDirectionAndIntensity.xyz);
    Key.Radiance = Globals.SunColorAndIblIntensity.rgb * Globals.SunDirectionAndIntensity.w;
    Key.LightIndex = NoLocalLight;
    if (Globals.LocalLightCount == 0u || Globals.ToonKeyLightIndex >= Globals.LocalLightCount) {
        Key.CastShadow = EvaluateDirectionalShadow(Globals, P, GeomN, Key.L, Character);
        return Key;
    }
    Key.LightIndex = Globals.ToonKeyLightIndex;
    GpuLocalLight Light = LoadLocalLight(Globals, Key.LightIndex);
    float3 LocalL;
    float3 LocalRadiance;
    if (!EvaluateLocalLight(Light, P, LocalL, LocalRadiance)) {
        LocalRadiance = float3(0.0, 0.0, 0.0);
    }
    float3 ToKey = Light.PositionAndRange.xyz - P;
    Key.L = (dot(ToKey, ToKey) > 1e-8) ? normalize(ToKey) : Key.L;
    Key.Radiance = LocalRadiance;
    Key.CastShadow = EvaluateLocalShadow(Globals, Light, P, GeomN, Character);
    return Key;
}

uint ResolveShadingModel(GpuInstanceData Instance, GpuMaterialData Material) {
    if ((Instance.Flags & InstanceFlagOverrideShading) != 0u) {
        return (Instance.Flags >> InstanceOverrideModelShift) & InstanceOverrideModelMask;
    }
    return Material.ShadingModel;
}

public PbrFragmentOutput EvaluatePbrFragmentWithSurface<TSurface : ISurfaceMaterial, let IncludeToon : bool>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];

    SurfaceFrame Frame = ComputeSurfaceFrame(Input, Material, IsFrontFace);
    float3 GeomN = Frame.GeomN;
    float3 T = Frame.T;
    float3 B = Frame.B;

    float2 AlbedoUv = Input.Uv0 +
                      ComputeEyeParallaxOffset(Globals, Material, normalize(-Input.CameraRelativePosition), T, B,
                                               GeomN);

    float4 AlbedoSample =
        BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)].Sample(AlbedoUv);
    float4 BaseColor = AlbedoSample * Material.BaseColorFactor * Input.VertexColor;

    float3 N = SampleShadingNormal(Material, Frame, Input.Uv0);

    float3 OrmSample =
        BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].Sample(Input.Uv0).rgb;
    float Ao = lerp(1.0, OrmSample.r, saturate(Material.GetOcclusionStrength()));
    float Roughness = SampleRoughness(Material, Input.Uv0);
    float Metallic = saturate(OrmSample.b * Material.GetMetallicFactor());

    float3 Emissive =
        BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)].Sample(Input.Uv0).rgb *
        Material.EmissiveAndNormalScale.xyz;

    float3 V = (Globals.CameraOrthographic != 0u)
        ? Globals.CameraRelativeView[2].xyz
        : normalize(Globals.ShadingEyePosition.xyz - Input.CameraRelativePosition);

    SurfaceEvaluationInput EvaluationInput;
    EvaluationInput.CameraRelativePosition = Input.CameraRelativePosition;
    EvaluationInput.WrappedWorldPosition = Input.CameraRelativePosition + Globals.PatternOriginAndTime.xyz;
    EvaluationInput.GeomNormal = GeomN;
    EvaluationInput.ShadingNormal = N;
    EvaluationInput.ViewDirection = V;
    EvaluationInput.Uv0 = Input.Uv0;
    EvaluationInput.Uv1 = Input.Uv1;
    EvaluationInput.VertexColor = Input.VertexColor;
    EvaluationInput.ShaderParams = Instance.ShaderParams;
    EvaluationInput.BaseColor = BaseColor;
    EvaluationInput.Emissive = Emissive;
    EvaluationInput.Metallic = Metallic;
    EvaluationInput.Roughness = Roughness;
    EvaluationInput.Ao = Ao;
    EvaluationInput.TimeSec = Globals.PatternOriginAndTime.w;
    EvaluationInput.Material = Material;

    SurfaceEvaluationOutput EvaluationOutput = SurfaceShader.EvaluateSurface(EvaluationInput);
    BaseColor = EvaluationOutput.BaseColor;
    Emissive = EvaluationOutput.Emissive;
    N = EvaluationOutput.ShadingNormal;
    Metallic = saturate(EvaluationOutput.Metallic);
    Roughness = clamp(EvaluationOutput.Roughness, 0.045, 1.0);
    Ao = saturate(EvaluationOutput.Ao);

    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u && BaseColor.a < Material.GetAlphaCutoff()) {
        discard;
    }

    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    float3 SurfaceBaseColor = BaseColor.rgb;
    DecalBlend Decals = NoDecals();
    float WetDarkening = 1.0;
    float WaterCoverage = 0.0;
    if (Globals.DecalCount > 0u) {
        Decals = EvaluateDecals(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, PositionDx,
                                PositionDy);
        BaseColor.rgb = lerp(BaseColor.rgb, Decals.Color, Decals.Coverage);
        Roughness = lerp(Roughness, Decals.Roughness, Decals.RoughnessWeight);
        const float WetnessWidth = fwidth(Decals.Wetness);
        if (Decals.Wetness > 0.0) {
            const WetSurface Wet = WetTheSurface(N, Decals.WaterNormal, Roughness, Metallic, Decals.Wetness,
                                                 WetnessWidth);
            N = Wet.N;
            Roughness = Wet.Roughness;
            WetDarkening = Wet.Darkening;
            WaterCoverage = Wet.WaterCoverage;
            BaseColor.rgb *= WetDarkening;
        }
    }

    bool NeutralMaterial = Globals.VisualizationMode == VisualizationModeLightingOnly ||
                           Globals.VisualizationMode == VisualizationModeDetailLighting;
    float3 MaterialBaseColor = BaseColor.rgb;
    if (NeutralMaterial) {
        BaseColor.rgb = float3(0.5, 0.5, 0.5);
        Metallic = 0.0;
        Emissive = float3(0.0, 0.0, 0.0);
        if (Globals.VisualizationMode == VisualizationModeLightingOnly) {
            N = GeomN;
        }
    }

    uint ShadingModel = ResolveShadingModel(Instance, Material);

    float3 L = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunIntensity = Globals.SunDirectionAndIntensity.w;
    float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunIntensity;
    float IblIntensity = Globals.SunColorAndIblIntensity.w;

    float3 FinalHdr = float3(0.0, 0.0, 0.0);
    float3 ToonDebugColor = float3(0.0, 0.0, 0.0);
    float2 ScreenOcclusion = SampleScreenOcclusion(Globals, Input.Position.xy);
    float4 ScreenReflection = float4(0.0, 0.0, 0.0, 0.0);

    if (ShadingModel == ShadingModelUnlit) {
        FinalHdr = BaseColor.rgb + Emissive;
    } else if (IncludeToon && ShadingModel == ShadingModelToon) {
        ToonSurface Surface;
        Surface.BaseColor = BaseColor.rgb;
        Surface.ShadeTextureColor =
            BindlessTextures[NonUniformResourceIndex(Material.CustomBindlessIndex)].Sample(AlbedoUv).rgb;
        float3 ShadeRatio = saturate(Surface.ShadeTextureColor / max(SurfaceBaseColor, float3(1e-3, 1e-3, 1e-3)));
        Surface.ShadeTextureColor = lerp(Surface.ShadeTextureColor, Decals.Color * ShadeRatio, Decals.Coverage) *
                                    WetDarkening;
        if (NeutralMaterial) {
            Surface.ShadeTextureColor = BaseColor.rgb;
        }
        Surface.Emissive = Emissive;
        Surface.N = N;
        Surface.GeomN = GeomN;
        Surface.T = T;
        Surface.B = B;
        Surface.V = V;
        Surface.CameraRelativePosition = Input.CameraRelativePosition;
        Surface.Uv0 = Input.Uv0;
        Surface.FragmentCoordinate = Input.Position.xy;
        Surface.Roughness = Roughness;
        Surface.Metallic = Metallic;
        Surface.Ao = Ao;
        Surface.AllowSceneDepth = (Push.PassFlags & PassFlagNoSceneDepth) == 0u;
        Surface.ScreenAo = ScreenOcclusion.x;
        Surface.ContactShadow = ScreenOcclusion.y;
        ToonKeyLight Key = EvaluateToonKeyLight(Globals, Input.CameraRelativePosition, GeomN,
                                                Instance.GetShadowCharacter());
        Surface.L = Key.L;
        Surface.KeyRadiance = Key.Radiance;
        if (Key.LightIndex != NoLocalLight) {
            Surface.ContactShadow = 1.0;
        }
        FinalHdr = EvaluateToonShading(Globals, Instance, Material, Surface, Key.CastShadow, ToonDebugColor);
        if (Globals.LocalLightCount > 0u) {
            FinalHdr += EvaluateLocalLightsToon(Globals, Input.Position.xy, Input.CameraRelativePosition, N, GeomN, V,
                                                BaseColor.rgb, Key.LightIndex, ToonLightMax(Globals));
        }
    } else {
        float NdotV = max(dot(N, V), 1e-4);
        float3 F0 = lerp(lerp(Material.DielectricSpecular.rgb, BaseColor.rgb, Metallic), WaterSpecular, WaterCoverage);
        float F90 = lerp(lerp(Material.DielectricSpecular.a, 1.0, Metallic), 1.0, WaterCoverage);

        float2 EnvironmentBrdf = float2(1.0 - Roughness, 0.02);
        if (Globals.BrdfLutBindless != 0xFFFFFFFFu) {
            EnvironmentBrdf = BindlessTextures[NonUniformResourceIndex(Globals.BrdfLutBindless)]
                          .SampleLevel(float2(NdotV, Roughness), 0.0)
                          .rg;
        }

        PbrSurface Surface;
        Surface.N = N;
        Surface.V = V;
        Surface.NdotV = NdotV;
        Surface.DiffuseAlbedo = BaseColor.rgb * (1.0 - Metallic);
        Surface.F0 = F0;
        Surface.F90 = F90;
        Surface.Roughness = Roughness;
        Surface.EnergyCompensation = ComputeEnergyCompensation(F0, EnvironmentBrdf);
        Surface.ClearcoatFactor = Material.GetClearcoatFactor();
        Surface.ClearcoatRoughness = Material.GetClearcoatRoughness();
        Surface.ClearcoatN = GeomN;
        Surface.ClearcoatNdotV = max(dot(GeomN, V), 1e-4);

        float Shadow =
            (dot(N, L) > 0.0)
                ? EvaluateDirectionalShadow(Globals, Input.CameraRelativePosition, GeomN, L) * ScreenOcclusion.y
                : 0.0;
        float3 DirectLighting = EvaluatePbrDirectLight(Surface, L, SunRadiance * Shadow);

        float3 FAmbient = FresnelSchlickRoughness(NdotV, F0, Roughness);

        ProbeBlend Probes = ComputeProbeBlend(Globals, Input.CameraRelativePosition);
        float3 Irradiance = SampleBlendedIrradiance(Globals, Probes, N);

        float3 R = reflect(-V, N);
        float3 PrefilteredSpecular =
            SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, R, Roughness * PrefilteredCubeMaxLod,
                                  Irradiance);

        float HorizonOcclusion = saturate(1.0 + dot(R, GeomN));
        HorizonOcclusion *= HorizonOcclusion;

        float3 SpecularWeight = FAmbient * EnvironmentBrdf.x + F90 * EnvironmentBrdf.y;
        float Ems = 1.0 - (EnvironmentBrdf.x + EnvironmentBrdf.y);
        float3 FresnelAverage = F0 + (1.0 - F0) / 21.0;
        float3 MultiScatter = SpecularWeight * FresnelAverage * Ems / (1.0 - Ems * FresnelAverage);
        float3 DiffuseIrradiance =
            BlendGiIrradiance(Globals, Input.CameraRelativePosition, N, V, Irradiance * IblIntensity);
        float3 AmbientDiffuse =
            (max(1.0 - SpecularWeight - MultiScatter, 0.0) * Surface.DiffuseAlbedo + MultiScatter) *
            DiffuseIrradiance;
        float3 AmbientSpecular = PrefilteredSpecular * SpecularWeight * HorizonOcclusion;
        float ScreenAo = ScreenOcclusion.x;
        ScreenReflection = SampleScreenReflection(Globals, Input.Position.xy);
        const bool HasClearcoat = Surface.ClearcoatFactor > 0.0;
        float BaseScreenReflection = HasClearcoat ? 0.0 : ScreenReflection.a;
        float3 Ambient = (AmbientDiffuse * ScreenAo + AmbientSpecular *
                                                          ComputeSpecularOcclusion(NdotV, ScreenAo, Roughness) *
                                                          ((1.0 - BaseScreenReflection) * IblIntensity)) *
                             Ao +
                         ScreenReflection.rgb * SpecularWeight * (BaseScreenReflection * Ao);
        if (HasClearcoat) {
            float CoatFresnel = ClearcoatFresnel(Surface.ClearcoatNdotV, Surface.ClearcoatFactor);
            float3 CoatR = reflect(-V, Surface.ClearcoatN);
            float3 CoatProbe =
                SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, CoatR,
                                      Surface.ClearcoatRoughness * PrefilteredCubeMaxLod, Irradiance) *
                ComputeSpecularOcclusion(Surface.ClearcoatNdotV, ScreenAo, Surface.ClearcoatRoughness);
            float3 Coat = (CoatProbe * ((1.0 - ScreenReflection.a) * IblIntensity) +
                           ScreenReflection.rgb * ScreenReflection.a) *
                          (CoatFresnel * Ao);
            Ambient = Ambient * (1.0 - CoatFresnel) + Coat;
        }

        FinalHdr = DirectLighting + Ambient + Emissive;
        if (Globals.LocalLightCount > 0u) {
            FinalHdr +=
                EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface);
        }
    }

    float2 Velocity = float2(2.0, 2.0);
    if (Input.CurrentUnjitteredClip.w > 1e-3 && Input.PreviousUnjitteredClip.w > 1e-3) {
        float2 CurrentUv =
            float2((Input.CurrentUnjitteredClip.x / Input.CurrentUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.CurrentUnjitteredClip.y / Input.CurrentUnjitteredClip.w) * 0.5);
        float2 PreviousUv =
            float2((Input.PreviousUnjitteredClip.x / Input.PreviousUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.PreviousUnjitteredClip.y / Input.PreviousUnjitteredClip.w) * 0.5);
        Velocity = CurrentUv - PreviousUv;
    }

    uint Mode = Globals.VisualizationMode;
    float VisualizationShape = 0.35 + 0.65 * saturate(dot(N, V));
    if (Mode == VisualizationModeWorldNormal) {
        FinalHdr = N * 0.5 + 0.5;
    } else if (Mode == VisualizationModeOrmMaterial) {
        FinalHdr = float3(Ao, Roughness, Metallic);
    } else if (Mode == VisualizationModeScreenOcclusion) {
        FinalHdr = float3(ScreenOcclusion.x, ScreenOcclusion.y, 0.0);
    } else if (Mode == VisualizationModeToonRamp || Mode == VisualizationModeToonShadow ||
               Mode == VisualizationModeToonFaceSdf) {
        FinalHdr = ToonDebugColor;
    } else if (Mode == VisualizationModePartRole) {
        FinalHdr =
            (ShadingModel == ShadingModelToon) ? PartRoleDebugColor(Material.PartRole) : float3(0.05, 0.05, 0.05);
    } else if (Mode == VisualizationModeCsmCascades) {
        float ViewDistance = length(Input.CameraRelativePosition);
        if (ViewDistance < Globals.CascadeSplitsViewZ.x) {
            FinalHdr *= float3(1.2, 0.6, 0.6);
        } else if (ViewDistance < Globals.CascadeSplitsViewZ.y) {
            FinalHdr *= float3(0.6, 1.2, 0.6);
        } else if (ViewDistance < Globals.CascadeSplitsViewZ.z) {
            FinalHdr *= float3(0.6, 0.8, 1.3);
        } else {
            FinalHdr *= float3(1.2, 1.1, 0.5);
        }
    } else if (Mode == VisualizationModeUnlit) {
        FinalHdr = MaterialBaseColor + Emissive;
    } else if (Mode == VisualizationModeBaseColor) {
        FinalHdr = MaterialBaseColor;
    } else if (Mode == VisualizationModeRoughness) {
        FinalHdr = float3(Roughness, Roughness, Roughness);
    } else if (Mode == VisualizationModeMetallic) {
        FinalHdr = float3(Metallic, Metallic, Metallic);
    } else if (Mode == VisualizationModeShadingModel) {
        FinalHdr = ShadingModelVisualizationColor(ShadingModel) * VisualizationShape;
    } else if (Mode == VisualizationModeWireframe) {
        FinalHdr = ((Push.PassFlags & PassFlagWireframe) != 0u) ? float3(0.3, 0.9, 1.0)
                                                                 : float3(0.06, 0.06, 0.07) * VisualizationShape;
    } else if (Mode == VisualizationModeMeshLod) {
        uint Lod = (Instance.Flags >> InstanceLodLevelShift) & InstanceLodLevelMask;
        FinalHdr = MeshLodVisualizationColor(Lod) * VisualizationShape;
    } else if (Mode == VisualizationModeSceneDepth) {
        float ViewDistance = length(Input.CameraRelativePosition);
        float Near = 1.0 - saturate(log2(1.0 + ViewDistance) / log2(1001.0));
        FinalHdr = float3(Near, Near, Near);
    } else if (Mode == VisualizationModeMotionVectors) {
        float2 VelocityPixels = (Velocity.x > 1.5) ? float2(0.0, 0.0) : Velocity * Globals.ViewportSizeAndInverse.xy;
        FinalHdr = MotionVisualizationColor(VelocityPixels);
    } else if (Mode == VisualizationModeScreenReflections) {
        FinalHdr = ScreenReflection.rgb * ScreenReflection.a;
    } else if (Mode == VisualizationModeLightComplexity) {
        uint LightCount = 0u;
        if (Globals.LocalLightCount > 0u) {
            LightCount = LoadLocalLightCluster(Globals, Input.Position.xy, Input.CameraRelativePosition).y;
        }
        FinalHdr = LightCountVisualizationColor(LightCount) * VisualizationShape;
    }

    PbrFragmentOutput Out;
    Out.HdrColor = float4(max(FinalHdr, float3(0.0, 0.0, 0.0)), BaseColor.a);
    Out.Velocity = Velocity;
    return Out;
}

public float4 EvaluatePbrTransparentWithSurface<TSurface : ISurfaceMaterial>(
    PbrVertexOutput Input,
    bool IsFrontFace,
    TSurface SurfaceShader
) {
    PbrFragmentOutput Output = EvaluatePbrFragmentWithSurface<TSurface, true>(Input, IsFrontFace, SurfaceShader);
    float Alpha = saturate(Output.HdrColor.a);
    if ((Push.PassFlags & PassFlagSeeThrough) != 0u) {
        GpuSceneGlobals SeeThroughGlobals =
            SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
        GpuInstanceData Instance =
            InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
        float SeeThroughFade = EvaluateToonSeeThroughFade(SeeThroughGlobals, Instance, Input.Position.xy,
                                                          Input.CameraRelativePosition);
        Alpha *= Push.PassAlphaScale * SeeThroughFade;
    }
    float3 Color = Output.HdrColor.rgb;
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    if ((Push.PassFlags & PassFlagApplyFog) != 0u && Globals.FogParamsBindless != 0xFFFFFFFFu) {
        GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        float ViewDepth = -mul(Globals.CameraRelativeView, float4(Input.CameraRelativePosition, 1.0)).z;
        float4 Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, Input.Position.xy, ViewDepth);
        Color = Color * saturate(Volume.a) + max(Volume.rgb, float3(0.0, 0.0, 0.0));
    }
    return float4(Color, Alpha);
}

[shader("fragment")]
PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<DefaultSurfaceMaterial, true>(Input, IsFrontFace, DefaultSurfaceMaterial());
}

[shader("fragment")]
PbrFragmentOutput FragmentMainWithoutToon(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<DefaultSurfaceMaterial, false>(Input, IsFrontFace, DefaultSurfaceMaterial());
}

[shader("fragment")]
float4 FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace)
    : SV_Target0 {
    return EvaluatePbrTransparentWithSurface<DefaultSurfaceMaterial>(Input, IsFrontFace, DefaultSurfaceMaterial());
}

[shader("fragment")]
void FragmentMainDepthOnly(PbrVertexOutput Input) {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        float Alpha =
            BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)].Sample(Input.Uv0).a *
            Material.BaseColorFactor.a * Input.VertexColor.a;
        if (Alpha < Material.GetAlphaCutoff()) {
            discard;
        }
    }
}

[shader("fragment")]
float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        float Alpha =
            BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)].Sample(Input.Uv0).a *
            Material.BaseColorFactor.a * Input.VertexColor.a;
        if (Alpha < Material.GetAlphaCutoff()) {
            discard;
        }
    }
    SurfaceFrame Frame = ComputeSurfaceFrame(Input, Material, IsFrontFace);
    float3 N = SampleShadingNormal(Material, Frame, Input.Uv0);
    uint ShadingModel = ResolveShadingModel(Instance, Material);
    if (ShadingModel == ShadingModelToon || ShadingModel == ShadingModelUnlit) {
        return float4(N, 1.0);
    }
    if (Material.GetClearcoatFactor() > 0.0) {
        return float4(Frame.GeomN, Material.GetClearcoatRoughness());
    }
    float Roughness = SampleRoughness(Material, Input.Uv0);
    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    if (Globals.DecalCount > 0u) {
        DecalBlend Decals = EvaluateDecals(Globals, Input.Position.xy, Input.CameraRelativePosition, Frame.GeomN,
                                           PositionDx, PositionDy);
        Roughness = lerp(Roughness, Decals.Roughness, Decals.RoughnessWeight);
        const float WetnessWidth = fwidth(Decals.Wetness);
        if (Decals.Wetness > 0.0) {
            const float Metallic = saturate(
                BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].Sample(Input.Uv0).b *
                Material.GetMetallicFactor());
            const WetSurface Wet = WetTheSurface(N, Decals.WaterNormal, Roughness, Metallic, Decals.Wetness,
                                                 WetnessWidth);
            N = Wet.N;
            Roughness = Wet.Roughness;
        }
    }
    return float4(N, Roughness);
}

[shader("fragment")]
PbrFragmentOutput OutlineFragmentMain(PbrVertexOutput Input) {
    GpuSceneGlobals Globals =
        SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    GpuInstanceData Instance =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];

    float4 AlbedoSample =
        BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)].Sample(Input.Uv0);
    float4 BaseColor = AlbedoSample * Material.BaseColorFactor * float4(Input.VertexColor.rgb, 1.0);
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u && BaseColor.a < Material.GetAlphaCutoff()) {
        discard;
    }
    if (Material.ToonControlBindlessIndex != 0xFFFFFFFFu) {
        float OutlineMask =
            BindlessTextures[NonUniformResourceIndex(Material.ToonControlBindlessIndex)].Sample(Input.Uv0).a;
        if (OutlineMask < 0.02) {
            discard;
        }
    }

    float3 Emissive =
        BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)].Sample(Input.Uv0).rgb *
        Material.EmissiveAndNormalScale.xyz;
    float3 RichBase = lerp(BaseColor.rgb, BaseColor.rgb * BaseColor.rgb, 0.40);
    float3 Tint = lerp(Globals.ToonOutlineColorAndBias.rgb, Material.OutlineColor.rgb,
                       saturate(Material.OutlineColor.a));
    ToonKeyLight Key = EvaluateToonKeyLight(Globals, Input.CameraRelativePosition, normalize(Input.WorldNormal),
                                            Instance.GetShadowCharacter());
    float KeyVisibility = lerp(1.0, Key.CastShadow, saturate(Material.GetShadowScale()));
    float3 V = (Globals.CameraOrthographic != 0u)
        ? Globals.CameraRelativeView[2].xyz
        : normalize(Globals.ShadingEyePosition.xyz - Input.CameraRelativePosition);
    ProbeBlend Probes = ComputeProbeBlend(Globals, Input.CameraRelativePosition);
    float3 Irradiance =
        SampleToonIrradiance(Globals, Probes, Input.CameraRelativePosition, V, float3(0.0, 1.0, 0.0));
    float3 Light =
        Key.Radiance * (KeyVisibility * Globals.ToonLightParams.x / Pi) * 0.6 + Irradiance * Globals.ToonLightParams.y;

    float2 Velocity = float2(2.0, 2.0);
    if (Input.CurrentUnjitteredClip.w > 1e-3 && Input.PreviousUnjitteredClip.w > 1e-3) {
        float2 CurrentUv =
            float2((Input.CurrentUnjitteredClip.x / Input.CurrentUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.CurrentUnjitteredClip.y / Input.CurrentUnjitteredClip.w) * 0.5);
        float2 PreviousUv =
            float2((Input.PreviousUnjitteredClip.x / Input.PreviousUnjitteredClip.w) * 0.5 + 0.5,
                   0.5 - (Input.PreviousUnjitteredClip.y / Input.PreviousUnjitteredClip.w) * 0.5);
        Velocity = CurrentUv - PreviousUv;
    }

    PbrFragmentOutput Out;
    Out.HdrColor = float4(max(RichBase * Tint * Light + Emissive * 0.35, float3(0.0, 0.0, 0.0)), 1.0);
    Out.Velocity = Velocity;
    return Out;
}
