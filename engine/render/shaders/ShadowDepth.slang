import PbrCommon;

struct ShadowPushConstants {
    float4x4 LightViewProj;
    uint InstanceBufferBindless;
    uint MaterialBufferBindless;
    uint ExtraVertexBufferBindless;
    uint Reserved1;
};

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

[shader("vertex")]
ShadowVertexOutput VertexMain(ShadowVertexInput Input,
                              uint VertexId : SV_VertexID,
                              uint InstanceId : SV_InstanceID,
                              uint BaseInstance : SV_StartInstanceLocation) {
    uint GlobalInstanceIdx = BaseInstance + InstanceId;
    GpuInstanceData Inst =
        InstanceBuffers[NonUniformResourceIndex(Push.InstanceBufferBindless)][GlobalInstanceIdx];

    float4 WorldRelPos = mul(Inst.CameraRelativeModel, float4(Input.Position, 1.0));
    float VertexAlpha = 1.0;
    if ((Inst.Flags & 6u) == 6u && Push.ExtraVertexBufferBindless != 0xFFFFFFFFu) {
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
    if ((Mat.MaterialFlags & 1u) != 0u) {
        float Alpha = Mat.BaseColorFactor.a * Input.AlphaTint *
                      BindlessTextures[NonUniformResourceIndex(Mat.AlbedoBindlessIndex)]
                          .Sample(Input.Uv)
                          .a;
        if (Alpha < Mat.PbrFactors.w) {
            discard;
        }
    }
}
