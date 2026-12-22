import PbrCommon;

struct ShadowPushConstants {
    float4x4 LightViewProj;
    uint InstanceBufferBindless;
    uint MaterialBufferBindless;
    uint ExtraVertexBufferBindless;
    uint SkinVertexBufferBindless;
    uint BonePaletteBufferBindless;
    uint MorphDeltaBufferBindless;
    uint ActiveMorphBufferBindless;
    uint Reserved2;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSkinVertex> SkinVertexBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4x4> BonePaletteBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMorphDeltaVertex> MorphDeltaBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuActiveMorphChannel> ActiveMorphBuffers[];

[[vk::push_constant]] ConstantBuffer<ShadowPushConstants> Push;

struct ShadowVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float2 Uv0 : TEXCOORD0;
};

struct ShadowVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint MaterialIndex : TEXCOORD1;
    [[vk::location(2)]] float AlphaTint : TEXCOORD2;
};

struct ShadowWithCasterVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint MaterialIndex : TEXCOORD1;
    [[vk::location(2)]] float AlphaTint : TEXCOORD2;
    [[vk::location(3)]] nointerpolation float CharacterId : TEXCOORD3;
};

ShadowVertexOutput TransformShadowVertex(ShadowVertexInput Input, uint VertexId, GpuInstanceData Instance) {
    float3 BasePosition = Input.Position;
    if ((Instance.Flags & InstanceFlagHasMorph) != 0u && Instance.ActiveMorphCount > 0u &&
        Push.MorphDeltaBufferBindless != 0xFFFFFFFFu &&
        Push.ActiveMorphBufferBindless != 0xFFFFFFFFu) {
        for (uint MIndex = 0u; MIndex < Instance.ActiveMorphCount; ++MIndex) {
            GpuActiveMorphChannel Ch =
                ActiveMorphBuffers[NonUniformResourceIndex(Push.ActiveMorphBufferBindless)]
                                  [Instance.ActiveMorphOffset + MIndex];
            GpuMorphDeltaVertex Delta =
                MorphDeltaBuffers[NonUniformResourceIndex(Push.MorphDeltaBufferBindless)]
                                 [Instance.MorphDeltaBase + Ch.TargetIndex * Instance.MorphVertexStride +
                                  VertexId];
            BasePosition += Delta.DeltaPosition * Ch.Weight;
        }
    }

    float3 LocalPosition = BasePosition;
    if ((Instance.Flags & InstanceFlagHasSkinning) != 0u && Instance.BoneCount > 0u &&
        Push.SkinVertexBufferBindless != 0xFFFFFFFFu &&
        Push.BonePaletteBufferBindless != 0xFFFFFFFFu) {
        GpuSkinVertex SkinVertex =
            SkinVertexBuffers[NonUniformResourceIndex(Push.SkinVertexBufferBindless)]
                             [Instance.SkinVertexBase + VertexId];
        uint4 JIndex;
        float4 JWeight;
        UnpackSkinVertex(SkinVertex, JIndex, JWeight);

        uint MaxJoint = Instance.BoneCount - 1u;
        uint4 ClampedJ = min(JIndex, uint4(MaxJoint, MaxJoint, MaxJoint, MaxJoint));
        uint BaseOffset = Instance.BonePaletteOffset;

        float4x4 B0 =
            BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOffset + ClampedJ.x];
        float4x4 B1 =
            BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOffset + ClampedJ.y];
        float4x4 B2 =
            BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOffset + ClampedJ.z];
        float4x4 B3 =
            BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOffset + ClampedJ.w];

        LocalPosition = mul(B0, float4(BasePosition, 1.0)).xyz * JWeight.x +
                   mul(B1, float4(BasePosition, 1.0)).xyz * JWeight.y +
                   mul(B2, float4(BasePosition, 1.0)).xyz * JWeight.z +
                   mul(B3, float4(BasePosition, 1.0)).xyz * JWeight.w;
    }

    float4 WorldRelativePosition = mul(Instance.CameraRelativeModel, float4(LocalPosition, 1.0));
    float VertexAlpha = 1.0;
    const uint ExtraColorFlags = InstanceFlagHasExtra | InstanceFlagColor0;
    if ((Instance.Flags & ExtraColorFlags) == ExtraColorFlags && Push.ExtraVertexBufferBindless != 0xFFFFFFFFu) {
        GpuExtraVertex Extra =
            ExtraVertexBuffers[NonUniformResourceIndex(Push.ExtraVertexBufferBindless)]
                              [Instance.ExtraVertexBase + VertexId];
        VertexAlpha = UnpackRgba8Unorm(Extra.Color0Rgba8).a;
    }

    ShadowVertexOutput Out;
    Out.Position = mul(Push.LightViewProj, WorldRelativePosition);
    Out.Uv = Input.Uv0 * Instance.UvScale;
    Out.MaterialIndex = Instance.MaterialIndex;
    Out.AlphaTint = Instance.TintColor.a * VertexAlpha;
    return Out;
}

GpuInstanceData LoadInstance(uint InstanceIndex) {
    return InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][InstanceIndex];
}

[shader("vertex")]
ShadowVertexOutput VertexMain(ShadowVertexInput Input,
                              uint VertexId : SV_VertexID,
                              uint InstanceId : SV_InstanceID,
                              uint BaseInstance : SV_StartInstanceLocation) {
    return TransformShadowVertex(Input, VertexId, LoadInstance(BaseInstance + InstanceId));
}

[shader("vertex")]
ShadowWithCasterVertexOutput VertexMainWithCaster(ShadowVertexInput Input,
                                                  uint VertexId : SV_VertexID,
                                                  uint InstanceId : SV_InstanceID,
                                                  uint BaseInstance : SV_StartInstanceLocation) {
    const GpuInstanceData Instance = LoadInstance(BaseInstance + InstanceId);
    const ShadowVertexOutput Shadow = TransformShadowVertex(Input, VertexId, Instance);
    ShadowWithCasterVertexOutput Out;
    Out.Position = Shadow.Position;
    Out.Uv = Shadow.Uv;
    Out.MaterialIndex = Shadow.MaterialIndex;
    Out.AlphaTint = Shadow.AlphaTint;
    Out.CharacterId = float(Instance.GetShadowCharacter());
    return Out;
}

void DiscardMaskedTexel(float2 Uv, uint MaterialIndex, float AlphaTint) {
    GpuMaterialData Material =
        MaterialBuffers[NonUniformResourceIndex(Push.MaterialBufferBindless)][MaterialIndex];
    if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        float Alpha = Material.BaseColorFactor.a * AlphaTint *
                      BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                          .Sample(Uv)
                          .a;
        if (Alpha < Material.GetAlphaCutoff()) {
            discard;
        }
    }
}

[shader("fragment")]
void FragmentMain(ShadowVertexOutput Input) {
    DiscardMaskedTexel(Input.Uv, Input.MaterialIndex, Input.AlphaTint);
}

// Also fills the caster map (ShadowTap.slang).
[shader("fragment")]
float FragmentMainWithCaster(ShadowWithCasterVertexOutput Input) : SV_Target0 {
    DiscardMaskedTexel(Input.Uv, Input.MaterialIndex, Input.AlphaTint);
    return Input.CharacterId / 255.0;
}
