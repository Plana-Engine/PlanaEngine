import PbrCommon;

struct PbrPushConstants {
    uint GlobalsBufferBindless;
    uint InstanceBufferBindless;
    uint ExplicitInstanceIndex;
    uint UseExplicitInstance;
    uint PassFlags; // PassFlag* bits
    float PassAlphaScale;
    uint Reserved0;
    uint Reserved1;
};

static const uint PassFlagSeeThrough = 1u;      // Toon see-through blend (facing fade)
static const uint PassFlagNoSceneDepth = 2u;     // prepass depth is bound as an attachment
static const uint PassFlagNoScreenSpaceTextures = 4u; // transparent draws: screen textures hold the opaque behind
static const uint PassFlagWireframe = 8u;         // Wireframe visualization mode: line-raster overlay draw
static const uint PassFlagApplyFog = 16u;         // drawn after the fog apply pass: fog the surface at its depth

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

struct PbrVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 CameraRelativePosition : TEXCOORD0;
    [[vk::location(1)]] float3 WorldNormal : NORMAL0;
    [[vk::location(2)]] float4 WorldTangent : TANGENT0;
    [[vk::location(3)]] float2 Uv0 : TEXCOORD1;
    [[vk::location(4)]] float2 Uv1 : TEXCOORD2;
    [[vk::location(5)]] float4 VertexColor : COLOR0;
    [[vk::location(6)]] float4 CurrentUnjitteredClip : TEXCOORD3;
    [[vk::location(7)]] float4 PreviousUnjitteredClip : TEXCOORD4;
    [[vk::location(8)]] nointerpolation uint InstanceIndex : TEXCOORD5;
};

struct PbrFragmentOutput {
    float4 HdrColor : SV_Target0;
    float2 Velocity : SV_Target1;
};

// Shared morph + skinning + transform vertex path. OutlinePass extrudes the vertex along the
// cooker-smoothed normal (inverted hull) with FOV / distance compensated width.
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

    // Extract true columns of (CameraRelativeModel * SkinMatrix) via mul(M, basis) so normals and
    // tangents transform by the exact cofactor (inverse-transpose) regardless of matrix layout.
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
        // Slang SV_VertexID is 0-based relative to BaseVertex; Instance.ExtraVertexBase already
        // includes Submesh.BaseVertex.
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

    float OutlineDepthBias = 0.0;
    if (OutlinePass) {
        GpuMaterialData OutlineMaterial =
            MaterialBuffers[NonUniformResourceIndex(Globals.MaterialBufferBindless)][Instance.MaterialIndex];
        float3 RawOutlineN =
            Cof0 * OutlineLocalN.x + Cof1 * OutlineLocalN.y + Cof2 * OutlineLocalN.z;
        float3 OutlineN = (dot(RawOutlineN, RawOutlineN) > 1e-12) ? normalize(RawOutlineN) : N;

        float4 OutlineParams = Globals.ToonOutlineParams;
        float OutlineViewDepth = max(-mul(Globals.CameraRelativeView, CameraRelativePosition).z, 0.01);
        // World-space size of one pixel at this depth (FOV + viewport compensated).
        float PixelWorld =
            2.0 * Globals.CameraParams.z * OutlineViewDepth / max(Globals.ViewportSizeAndInverse.y, 1.0);
        float WidthScale = max(OutlineMaterial.ToonParams.x, 0.0);
        if ((Instance.Flags & InstanceFlagColor0) != 0u) {
            // COLOR_0 alpha paints per-vertex outline thickness (0 = hide the line).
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
    Out.Uv0 = Input.Uv0 * Instance.UvScale;
    Out.Uv1 = Uv1 * Instance.UvScale;
    Out.VertexColor = VColor * Instance.TintColor;
    Out.CurrentUnjitteredClip = mul(Globals.UnjitteredViewProj, CameraRelativePosition);
    Out.PreviousUnjitteredClip = mul(Globals.PreviousUnjitteredViewProj, PreviousCameraRelativePosition);
    Out.InstanceIndex = InstanceIndex;
    return Out;
}

// VisualizationModePartRole palette (asset::MaterialPartRole), listed in the visualization_mode Tuning description.
float3 PartRoleDebugColor(uint Role) {
    if (Role == PartRoleFace) {
        return float3(1.0, 0.75, 0.6); // peach
    } else if (Role == PartRoleSkin) {
        return float3(1.0, 0.4, 0.3); // coral
    } else if (Role == PartRoleHair) {
        return float3(0.6, 0.3, 1.0); // purple
    } else if (Role == PartRoleEye) {
        return float3(0.1, 0.9, 1.0); // cyan
    } else if (Role == PartRoleBrow) {
        return float3(1.0, 0.9, 0.1); // yellow
    } else if (Role == PartRoleCloth) {
        return float3(0.2, 0.8, 0.3); // green
    } else if (Role == PartRoleMetal) {
        return float3(0.2, 0.35, 1.0); // blue
    }
    return float3(0.5, 0.5, 0.5); // None: gray
}

// ShadingModel visualization palette: gray Lit PBR, orange Toon, cyan Unlit.
float3 ShadingModelVisualizationColor(uint Model) {
    if (Model == ShadingModelToon) {
        return float3(1.0, 0.55, 0.15);
    } else if (Model == ShadingModelUnlit) {
        return float3(0.15, 0.85, 1.0);
    }
    return float3(0.7, 0.7, 0.7);
}

// MeshLod visualization palette: white LOD0, green LOD1, yellow LOD2, red LOD3.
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

// LightComplexity heat map of the local lights in a cluster: black 0, blue 1, green 2-3, yellow 4-7, red 8+.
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

// MotionVectors: hue from the screen direction, brightness from the length (full at 32 pixels per frame).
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

// Screen-space occlusion of this pixel (ScreenOcclusion.slang): x = AO visibility, y = sun contact shadow visibility.
float2 SampleScreenOcclusion(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.ScreenOcclusionBindless == 0xFFFFFFFFu || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return float2(1.0, 1.0);
    }
    return BindlessTextures[NonUniformResourceIndex(Globals.ScreenOcclusionBindless)]
        .SampleLevel(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, 0.0)
        .rg;
}

// Screen-space reflection of this pixel (ScreenReflections.slang): rgb = reflected radiance, a = confidence (0 = keep
// the probes / sky IBL). The target can be half resolution; it is sampled at this pixel's screen position.
float4 SampleScreenReflection(GpuSceneGlobals Globals, float2 FragmentCoordinate) {
    if (Globals.ScreenReflectionBindless == 0xFFFFFFFFu || (Push.PassFlags & PassFlagNoScreenSpaceTextures) != 0u) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float4 Reflection = BindlessTextures[NonUniformResourceIndex(Globals.ScreenReflectionBindless)]
                            .SampleLevel(FragmentCoordinate * Globals.ViewportSizeAndInverse.zw, 0.0);
    return float4(max(Reflection.rgb, float3(0.0, 0.0, 0.0)), saturate(Reflection.a));
}

// Specular occlusion from diffuse AO (Lagarde & de Rousiers 2014, "Moving Frostbite to PBR"); 1 when Ao == 1.
float ComputeSpecularOcclusion(float NdotV, float Ao, float Roughness) {
    return saturate(pow(NdotV + Ao, exp2(-16.0 * Roughness - 1.0)) - 1.0 + Ao);
}

float SampleShadowCascadePcf(GpuSceneGlobals Globals, uint CascadeIndex, float3 CameraRelativePosition,
                             float3 GeomNormal, float3 LightDirection) {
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

    // Receiver slope bias in meters, from this cascade's real texel size: a PCF tap up to ~2 texels away sees the
    // surface tan(angle) * distance deeper. A fixed NDC bias would scale with the cascade's depth range (hundreds of
    // meters) and detach shadows from their casters (a gap between a foot and its shadow).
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
            float3 Coordinate = float3(ShadowUv + Offset, float(CascadeIndex));
            Sum += BindlessShadowArrays[NonUniformResourceIndex(Globals.ShadowArrayBindless)]
                       .SampleCmpLevelZero(Coordinate, RefDepth);
        }
    }
    return Sum / 9.0;
}

float EvaluateDirectionalShadow(GpuSceneGlobals Globals, float3 CameraRelativePosition, float3 GeomNormal,
                                float3 LightDirection) {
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

    float Shadow = SampleShadowCascadePcf(Globals, CascadeIndex, CameraRelativePosition, GeomNormal, LightDirection);

    // Smooth blend across cascade boundaries (last 10% of split range)
    float SplitEnd = Globals.CascadeSplitsViewZ[CascadeIndex];
    float SplitStart = (CascadeIndex == 0u) ? 0.0 : Globals.CascadeSplitsViewZ[CascadeIndex - 1u];
    float BlendBand = max((SplitEnd - SplitStart) * 0.12, 0.25);
    if (CascadeIndex + 1u < Globals.CascadeCount && (SplitEnd - ViewDistance) < BlendBand) {
        float NextShadow =
            SampleShadowCascadePcf(Globals, CascadeIndex + 1u, CameraRelativePosition, GeomNormal, LightDirection);
        float T = saturate((SplitEnd - ViewDistance) / BlendBand);
        Shadow = lerp(NextShadow, Shadow, T);
    }

    return Shadow;
}

// Geometric normal (flipped on the back of double-sided materials) and the tangent frame around it.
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

// A tangent-space normal from a normal map's X and Y: shipping cooks store normal maps as BC5, which keeps only those
// two, so Z is rebuilt from unit length.
float3 DecodeNormalMap(float4 Texel) {
    float2 Xy = Texel.xy * 2.0 - 1.0;
    return float3(Xy, sqrt(saturate(1.0 - dot(Xy, Xy))));
}

// Shading normal: the material's normal map in the surface frame, with the tiling detail normal map (Lit PBR
// backgrounds) reoriented onto it (Barre-Brisebois & Hill 2012, "Blending in Detail").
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
    return clamp(OrmRoughness * Material.PbrFactors.y, 0.045, 1.0);
}

// The shading model this instance draws with: the material's, unless the instance overrides it.
uint ResolveShadingModel(GpuInstanceData Instance, GpuMaterialData Material) {
    if ((Instance.Flags & InstanceFlagOverrideShading) != 0u) {
        return (Instance.Flags >> InstanceOverrideModelShift) & InstanceOverrideModelMask;
    }
    return Material.ShadingModel;
}

PbrFragmentOutput EvaluatePbrFragmentImpl(PbrVertexOutput Input, bool IsFrontFace) {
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

    // ToonEye parallax iris: shift the albedo lookup against the view direction in tangent space.
    float2 AlbedoUv = Input.Uv0 +
                      ComputeEyeParallaxOffset(Globals, Material, normalize(-Input.CameraRelativePosition), T, B,
                                               GeomN);

    float4 AlbedoSample =
        BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)].Sample(AlbedoUv);
    float4 BaseColor = AlbedoSample * Material.BaseColorFactor * Input.VertexColor;

    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u && BaseColor.a < Material.PbrFactors.w) {
        discard;
    }

    float3 N = SampleShadingNormal(Material, Frame, Input.Uv0);

    float3 OrmSample =
        BindlessTextures[NonUniformResourceIndex(Material.OrmBindlessIndex)].Sample(Input.Uv0).rgb;
    float Ao = lerp(1.0, OrmSample.r, saturate(Material.PbrFactors.z));
    float Roughness = SampleRoughness(Material, Input.Uv0);
    float Metallic = saturate(OrmSample.b * Material.PbrFactors.x);

    // Decals replace the base color and move the roughness where they cover (derivatives taken before any branch).
    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    float3 SurfaceBaseColor = BaseColor.rgb;
    DecalBlend Decals = NoDecals();
    if (Globals.DecalCount > 0u) {
        Decals = EvaluateDecals(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, PositionDx,
                                PositionDy);
        BaseColor.rgb = lerp(BaseColor.rgb, Decals.Color, Decals.Coverage);
        Roughness = lerp(Roughness, Decals.Roughness, Decals.RoughnessWeight);
    }

    float3 Emissive =
        BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)].Sample(Input.Uv0).rgb *
        Material.EmissiveAndNormalScale.xyz;

    // LightingOnly / DetailLighting: light a neutral gray dielectric (DetailLighting keeps the normal map).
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

    float3 V = normalize(Globals.ShadingEyePosition.xyz - Input.CameraRelativePosition);
    float3 L = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunIntensity = Globals.SunDirectionAndIntensity.w;
    float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunIntensity;
    float IblIntensity = Globals.SunColorAndIblIntensity.w;

    float3 FinalHdr = float3(0.0, 0.0, 0.0);
    float3 ToonDebugColor = float3(0.0, 0.0, 0.0);
    float2 ScreenOcclusion = SampleScreenOcclusion(Globals, Input.Position.xy);
    float4 ScreenReflection = float4(0.0, 0.0, 0.0, 0.0);

    if (ShadingModel == ShadingModelUnlit) {
        // Unlit shading model
        FinalHdr = BaseColor.rgb + Emissive;
    } else if (ShadingModel == ShadingModelToon) {
        // Subculture NPR / PBR hybrid Toon sub-profiles (ToonShading.slang).
        ToonSurface Surface;
        Surface.BaseColor = BaseColor.rgb;
        Surface.ShadeTextureColor =
            BindlessTextures[NonUniformResourceIndex(Material.CustomBindlessIndex)].Sample(AlbedoUv).rgb;
        // Under a decal the shade color keeps the material's shade-to-base ratio, so the decal darkens in shadow
        // the way the material does.
        float3 ShadeRatio = saturate(Surface.ShadeTextureColor / max(SurfaceBaseColor, float3(1e-3, 1e-3, 1e-3)));
        Surface.ShadeTextureColor = lerp(Surface.ShadeTextureColor, Decals.Color * ShadeRatio, Decals.Coverage);
        if (NeutralMaterial) {
            Surface.ShadeTextureColor = BaseColor.rgb;
        }
        Surface.Emissive = Emissive;
        Surface.N = N;
        Surface.GeomN = GeomN;
        Surface.T = T;
        Surface.B = B;
        Surface.V = V;
        Surface.L = L;
        Surface.CameraRelativePosition = Input.CameraRelativePosition;
        Surface.Uv0 = Input.Uv0;
        Surface.FragmentCoordinate = Input.Position.xy;
        Surface.Roughness = Roughness;
        Surface.Metallic = Metallic;
        Surface.Ao = Ao;
        Surface.AllowSceneDepth = (Push.PassFlags & PassFlagNoSceneDepth) == 0u;
        Surface.ScreenAo = ScreenOcclusion.x;
        Surface.ContactShadow = ScreenOcclusion.y;
        Surface.KeyRadiance = SunRadiance;
        uint KeyLightIndex = 0xFFFFFFFFu;
        float Shadow = 1.0;
        // Characters skip occluders within SelfShadowSkipM toward the key light, so the chin, bangs and arms do not
        // cast blocky shadow-map shadows onto the character itself (ramp / face SDF own that shading), while walls
        // and props farther away still shadow it (Wuthering Waves, Unreal Fest 2025).
        const float SelfShadowSkipM = Globals.ToonIndirectRangeAndSelfShadow.z;
        if (Globals.LocalLightCount > 0u && Globals.ToonKeyLightIndex < Globals.LocalLightCount) {
            // A ToonKeyLight spot replaces the sun as the ramp / face SDF light (no sun cascades for it).
            KeyLightIndex = Globals.ToonKeyLightIndex;
            GpuLocalLight KeyLight = LoadLocalLight(Globals, KeyLightIndex);
            float3 KeyL;
            float3 KeyRadiance;
            if (!EvaluateLocalLight(KeyLight, Input.CameraRelativePosition, KeyL, KeyRadiance)) {
                KeyRadiance = float3(0.0, 0.0, 0.0);
            }
            float3 ToKey = KeyLight.PositionAndRange.xyz - Input.CameraRelativePosition;
            Surface.L = (dot(ToKey, ToKey) > 1e-8) ? normalize(ToKey) : L;
            Surface.KeyRadiance = KeyRadiance;
            float KeySkipM = min(SelfShadowSkipM, 0.5 * length(ToKey));
            Shadow = EvaluateLocalShadow(Globals, KeyLight, Input.CameraRelativePosition + Surface.L * KeySkipM, GeomN);
            Surface.ContactShadow = 1.0; // contact shadows are traced toward the sun only
        } else {
            Shadow = EvaluateDirectionalShadow(Globals, Input.CameraRelativePosition + L * SelfShadowSkipM, GeomN, L);
        }
        FinalHdr = EvaluateToonShading(Globals, Instance, Material, Surface, Shadow, ToonDebugColor);
        if (Globals.LocalLightCount > 0u) {
            FinalHdr += EvaluateLocalLightsToon(Globals, Input.Position.xy, Input.CameraRelativePosition, N, GeomN, V,
                                                BaseColor.rgb, KeyLightIndex);
        }
    } else {
        // Standard Metallic-Roughness LitPBR (Cook-Torrance GGX with multiple-scattering energy compensation +
        // Split-Sum IBL + 4-Cascade CSM)
        float NdotV = max(dot(N, V), 1e-4);
        // Dielectric F0 / F90 come from the material's IOR and specular (KHR_materials_ior / _specular).
        float3 F0 = lerp(Material.DielectricSpecular.rgb, BaseColor.rgb, Metallic);
        float F90 = lerp(Material.DielectricSpecular.a, 1.0, Metallic);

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
        Surface.ClearcoatFactor = Material.ClearcoatParams.x;
        Surface.ClearcoatRoughness = Material.ClearcoatParams.y;
        Surface.ClearcoatN = GeomN;
        Surface.ClearcoatNdotV = max(dot(GeomN, V), 1e-4);

        float Shadow =
            (dot(N, L) > 0.0)
                ? EvaluateDirectionalShadow(Globals, Input.CameraRelativePosition, GeomN, L) * ScreenOcclusion.y
                : 0.0;
        float3 DirectLighting = EvaluatePbrDirectLight(Surface, L, SunRadiance * Shadow);

        // Split-Sum IBL Ambient
        float3 FAmbient = FresnelSchlickRoughness(NdotV, F0, Roughness);

        ProbeBlend Probes = ComputeProbeBlend(Globals, Input.CameraRelativePosition);
        float3 Irradiance = SampleBlendedIrradiance(Globals, Probes, N);

        float3 R = reflect(-V, N);
        float MaxReflectionLod = 4.0;
        float3 PrefilteredSpecular =
            SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, R, Roughness * MaxReflectionLod,
                                  Irradiance);

        float HorizonOcclusion = saturate(1.0 + dot(R, GeomN));
        HorizonOcclusion *= HorizonOcclusion;

        // Single-scattered specular (FssEss) plus the multiple-scattered share (Fms * Ems), which is spread almost
        // evenly over the hemisphere and so lit by the irradiance; the diffuse lobe gets what both leave
        // (Fdez-Aguera 2019).
        float3 SpecularWeight = FAmbient * EnvironmentBrdf.x + F90 * EnvironmentBrdf.y;
        float Ems = 1.0 - (EnvironmentBrdf.x + EnvironmentBrdf.y);
        float3 FresnelAverage = F0 + (1.0 - F0) / 21.0;
        float3 MultiScatter = SpecularWeight * FresnelAverage * Ems / (1.0 - Ems * FresnelAverage);
        // Diffuse light from the probe GI where its volumes cover the point (already in scene units), from the
        // IBL and reflection probes elsewhere.
        float GiCoverage = 0.0;
        float3 DiffuseIrradiance = Irradiance * IblIntensity;
        if (Globals.GiVolumeCount > 0u) {
            float3 GiIrradiance = SampleGiIrradiance(Globals, Input.CameraRelativePosition, N, V, GiCoverage);
            DiffuseIrradiance = GiIrradiance + DiffuseIrradiance * (1.0 - GiCoverage);
        }
        float3 AmbientDiffuse =
            (max(1.0 - SpecularWeight - MultiScatter, 0.0) * Surface.DiffuseAlbedo + MultiScatter) *
            DiffuseIrradiance;
        float3 AmbientSpecular = PrefilteredSpecular * SpecularWeight * HorizonOcclusion;
        float ScreenAo = ScreenOcclusion.x;
        // Where a screen-space reflection hit, it replaces the probe / IBL reflection. It is scene radiance already
        // (last frame's lit image), so the IBL intensity and the screen AO, which the ray itself accounts for, do
        // not scale it; the material's own AO still does. On a clear-coated surface the ray was traced for the
        // coat (FragmentMainNormalRoughness), so it replaces the coat's reflection and the base keeps the probes.
        ScreenReflection = SampleScreenReflection(Globals, Input.Position.xy);
        const bool HasClearcoat = Surface.ClearcoatFactor > 0.0;
        float BaseScreenReflection = HasClearcoat ? 0.0 : ScreenReflection.a;
        float3 Ambient = (AmbientDiffuse * ScreenAo + AmbientSpecular *
                                                          ComputeSpecularOcclusion(NdotV, ScreenAo, Roughness) *
                                                          ((1.0 - BaseScreenReflection) * IblIntensity)) *
                             Ao +
                         ScreenReflection.rgb * SpecularWeight * (BaseScreenReflection * Ao);
        if (HasClearcoat) {
            // The coat reflects Fc of the environment and passes the rest to the base layer (Filament).
            float CoatFresnel = ClearcoatFresnel(Surface.ClearcoatNdotV, Surface.ClearcoatFactor);
            float3 CoatR = reflect(-V, Surface.ClearcoatN);
            float3 CoatProbe =
                SampleBlendedSpecular(Globals, Probes, Input.CameraRelativePosition, CoatR,
                                      Surface.ClearcoatRoughness * MaxReflectionLod, Irradiance) *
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

    // Facing-ratio shading for flat-color modes, so shapes stay readable.
    uint Mode = Globals.VisualizationMode;
    float VisualizationShape = 0.35 + 0.65 * saturate(dot(N, V));
    if (Mode == VisualizationModeWorldNormal) {
        FinalHdr = N * 0.5 + 0.5;
    } else if (Mode == VisualizationModeOrmMaterial) {
        FinalHdr = float3(Ao, Roughness, Metallic);
    } else if (Mode == VisualizationModeScreenOcclusion) {
        // Screen-space occlusion: red = AO visibility, green = sun contact shadow visibility.
        FinalHdr = float3(ScreenOcclusion.x, ScreenOcclusion.y, 0.0);
    } else if (Mode == VisualizationModeToonRamp || Mode == VisualizationModeToonShadow ||
               Mode == VisualizationModeToonFaceSdf) {
        FinalHdr = ToonDebugColor; // black on non-Toon surfaces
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
        // White at the camera, black at 1 km, log scale so near detail stays readable.
        float ViewDistance = length(Input.CameraRelativePosition);
        float Near = 1.0 - saturate(log2(1.0 + ViewDistance) / log2(1001.0));
        FinalHdr = float3(Near, Near, Near);
    } else if (Mode == VisualizationModeMotionVectors) {
        float2 VelocityPixels = (Velocity.x > 1.5) ? float2(0.0, 0.0) : Velocity * Globals.ViewportSizeAndInverse.xy;
        FinalHdr = MotionVisualizationColor(VelocityPixels);
    } else if (Mode == VisualizationModeScreenReflections) {
        // Black where no reflection hit (and on Toon / Unlit surfaces, which never take one).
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

[shader("fragment")]
PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentImpl(Input, IsFrontFace);
}

[shader("fragment")]
float4 FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace)
    : SV_Target0 {
    PbrFragmentOutput Output = EvaluatePbrFragmentImpl(Input, IsFrontFace);
    float Alpha = saturate(Output.HdrColor.a);
    if ((Push.PassFlags & PassFlagSeeThrough) != 0u) {
        // Eyes / eyebrows blended over bangs: only while the camera looks at the front of the face.
        GpuInstanceData Instance =
            InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][Input.InstanceIndex];
        float FacingFade = 1.0;
        if (Instance.FaceCenterAndRadius.w > 0.0) {
            float3 ToCamera = normalize(-Instance.FaceCenterAndRadius.xyz);
            FacingFade = smoothstep(0.05, 0.40, dot(normalize(Instance.FaceForward.xyz), ToCamera));
        }
        Alpha *= Push.PassAlphaScale * FacingFade;
    }
    float3 Color = Output.HdrColor.rgb;
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
    if ((Push.PassFlags & PassFlagApplyFog) != 0u && Globals.FogParamsBindless != 0xFFFFFFFFu) {
        // The color behind is fogged already: blending T * color + in-scatter over it fogs this surface correctly.
        GpuFogParams Fog = FogParamsBuffers[NonUniformResourceIndex(Globals.FogParamsBindless)][0];
        float ViewDepth = -mul(Globals.CameraRelativeView, float4(Input.CameraRelativePosition, 1.0)).z;
        float4 Volume = FogInFrontOf(Fog, Globals.FogIntegratedBindless, Input.Position.xy, ViewDepth);
        Color = Color * saturate(Volume.a) + max(Volume.rgb, float3(0.0, 0.0, 0.0));
    }
    return float4(Color, Alpha);
}

// Depth / stencil prepass: alpha-tested depth only (stencil role bits come from pipeline state).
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
        if (Alpha < Material.PbrFactors.w) {
            discard;
        }
    }
}

// Depth / stencil prepass that also writes the thin normal / roughness target screen-space reflections trace
// against: rgb = world normal with the normal map, a = roughness. Surfaces that take no screen-space reflection
// (Toon, Unlit) write roughness 1.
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
        if (Alpha < Material.PbrFactors.w) {
            discard;
        }
    }
    SurfaceFrame Frame = ComputeSurfaceFrame(Input, Material, IsFrontFace);
    float3 N = SampleShadingNormal(Material, Frame, Input.Uv0);
    uint ShadingModel = ResolveShadingModel(Instance, Material);
    if (ShadingModel == ShadingModelToon || ShadingModel == ShadingModelUnlit) {
        return float4(N, 1.0);
    }
    // A clear coat is the sharpest reflection the surface has, so the ray is traced for the coat (geometric
    // normal, coat roughness); the Lit pass puts it on the coat lobe.
    if (Material.ClearcoatParams.x > 0.0) {
        return float4(Frame.GeomN, Material.ClearcoatParams.y);
    }
    float Roughness = SampleRoughness(Material, Input.Uv0);
    // The same decal roughness as the Lit pass, so reflections trace for the surface it shades.
    float3 PositionDx = ddx(Input.CameraRelativePosition);
    float3 PositionDy = ddy(Input.CameraRelativePosition);
    if (Globals.DecalCount > 0u) {
        DecalBlend Decals = EvaluateDecals(Globals, Input.Position.xy, Input.CameraRelativePosition, Frame.GeomN,
                                           PositionDx, PositionDy);
        Roughness = lerp(Roughness, Decals.Roughness, Decals.RoughnessWeight);
    }
    return float4(N, Roughness);
}

// CharacterOutlinePass (inverted hull): albedo darkened by the outline tint, lit by the same
// direct + flattened ambient terms as the Toon surface so lines never glow in shadow.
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
    // COLOR_0 alpha drives outline width in the vertex stage, so it is excluded from coverage.
    float4 BaseColor = AlbedoSample * Material.BaseColorFactor * float4(Input.VertexColor.rgb, 1.0);
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u && BaseColor.a < Material.PbrFactors.w) {
        discard;
    }

    float3 Tint = lerp(Globals.ToonOutlineColorAndBias.rgb, Material.OutlineColor.rgb,
                       saturate(Material.OutlineColor.a));
    float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * Globals.SunDirectionAndIntensity.w;
    float3 Irradiance = Globals.SkyHorizonColor.rgb * 0.5;
    if (Globals.IrradianceCubeBindless != 0xFFFFFFFFu) {
        Irradiance =
            BindlessCubemaps[NonUniformResourceIndex(Globals.IrradianceCubeBindless)]
                .SampleLevel(float3(0.0, 1.0, 0.0), 0.0)
                .rgb;
    }
    float3 Light = SunRadiance * (Globals.ToonLightParams.x / Pi) * 0.6 +
                   Irradiance * (Globals.SunColorAndIblIntensity.w * Globals.ToonLightParams.y);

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
    Out.HdrColor = float4(max(BaseColor.rgb * Tint * Light, float3(0.0, 0.0, 0.0)), 1.0);
    Out.Velocity = Velocity;
    return Out;
}
