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

[shader("vertex")]
ShadowVertexOutput VertexMain(ShadowVertexInput Input,
                              uint VertexId : SV_VertexID,
                              uint InstanceId : SV_InstanceID,
                              uint BaseInstance : SV_StartInstanceLocation) {
    uint GlobalInstanceIdx = BaseInstance + InstanceId;
    GpuInstanceData Inst =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][GlobalInstanceIdx];

    float3 BasePos = Input.Position;
    if ((Inst.Flags & InstanceFlagHasMorph) != 0u && Inst.ActiveMorphCount > 0u &&
        Push.MorphDeltaBufferBindless != 0xFFFFFFFFu &&
        Push.ActiveMorphBufferBindless != 0xFFFFFFFFu) {
        for (uint MIdx = 0u; MIdx < Inst.ActiveMorphCount; ++MIdx) {
            GpuActiveMorphChannel Ch =
                ActiveMorphBuffers[NonUniformResourceIndex(Push.ActiveMorphBufferBindless)]
                                  [Inst.ActiveMorphOffset + MIdx];
            GpuMorphDeltaVertex Delta =
                MorphDeltaBuffers[NonUniformResourceIndex(Push.MorphDeltaBufferBindless)]
                                 [Inst.MorphDeltaBase + Ch.TargetIndex * Inst.MorphVertexStride +
                                  VertexId];
            BasePos += Delta.DeltaPos * Ch.Weight;
        }
    }

    float3 LocalPos = BasePos;
    if ((Inst.Flags & InstanceFlagHasSkinning) != 0u && Inst.BoneCount > 0u &&
        Push.SkinVertexBufferBindless != 0xFFFFFFFFu &&
        Push.BonePaletteBufferBindless != 0xFFFFFFFFu) {
        GpuSkinVertex SkinVtx =
            SkinVertexBuffers[NonUniformResourceIndex(Push.SkinVertexBufferBindless)]
                             [Inst.SkinVertexBase + VertexId];
        uint4 JIdx;
        float4 JWeight;
        UnpackSkinVertex(SkinVtx, JIdx, JWeight);

        uint MaxJoint = Inst.BoneCount - 1u;
        uint4 ClampedJ = min(JIdx, uint4(MaxJoint, MaxJoint, MaxJoint, MaxJoint));
        uint BaseOff = Inst.BonePaletteOffset;

        float4x4 B0 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.x];
        float4x4 B1 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.y];
        float4x4 B2 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.z];
        float4x4 B3 = BonePaletteBuffers[NonUniformResourceIndex(Push.BonePaletteBufferBindless)][BaseOff + ClampedJ.w];

        LocalPos = mul(B0, float4(BasePos, 1.0)).xyz * JWeight.x +
                   mul(B1, float4(BasePos, 1.0)).xyz * JWeight.y +
                   mul(B2, float4(BasePos, 1.0)).xyz * JWeight.z +
                   mul(B3, float4(BasePos, 1.0)).xyz * JWeight.w;
    }

    float4 WorldRelPos = mul(Inst.CameraRelativeModel, float4(LocalPos, 1.0));
    float VertexAlpha = 1.0;
    if ((Inst.Flags & (InstanceFlagHasExtra | InstanceFlagColor0)) == (InstanceFlagHasExtra | InstanceFlagColor0) && Push.ExtraVertexBufferBindless != 0xFFFFFFFFu) {
        GpuExtraVertex Extra =
            ExtraVertexBuffers[NonUniformResourceIndex(Push.ExtraVertexBufferBindless)]
                              [Inst.ExtraVertexBase + VertexId];
        VertexAlpha = UnpackRgba8Unorm(Extra.Color0Rgba8).a;
    }

    ShadowVertexOutput Out;
    Out.Position = mul(Push.LightViewProj, WorldRelPos);
    Out.Uv = Input.Uv0 * Inst.UvScale;
    Out.MaterialIndex = Inst.MaterialIndex;
    Out.AlphaTint = Inst.TintColor.a * VertexAlpha;
    return Out;
}

[shader("fragment")]
void FragmentMain(ShadowVertexOutput Input) {
    GpuMaterialData Mat =
        MaterialBuffers[NonUniformResourceIndex(Push.MaterialBufferBindless)][Input.MaterialIndex];
    if ((Mat.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
        float Alpha = Mat.BaseColorFactor.a * Input.AlphaTint *
                      BindlessTextures[NonUniformResourceIndex(Mat.AlbedoBindlessIndex)]
                          .Sample(Input.Uv)
                          .a;
        if (Alpha < Mat.PbrFactors.w) {
            discard;
        }
    }
}
