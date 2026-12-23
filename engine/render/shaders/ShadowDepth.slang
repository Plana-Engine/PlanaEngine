import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuInstanceData> InstanceBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuExtraVertex> ExtraVertexBuffers[];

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
    float4 WorldRelativePosition = mul(Instance.CameraRelativeModel, float4(Input.Position, 1.0));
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
