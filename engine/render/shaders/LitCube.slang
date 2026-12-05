import Common;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> BindlessBuffers[];

[[vk::push_constant]] ConstantBuffer<DrawPushConstants> Push;

struct CubeVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float3 Normal : NORMAL0;
    [[vk::location(2)]] float3 Color : COLOR0;
    [[vk::location(3)]] float2 Uv : TEXCOORD0;
};

struct CubeVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float3 WorldNormal : NORMAL0;
    [[vk::location(1)]] float3 Color : COLOR0;
    [[vk::location(2)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
CubeVertexOutput VertexMain(CubeVertexInput Input) {
    CubeVertexOutput Output;
    Output.Position = mul(Push.CameraRelativeMvp, float4(Input.Position, 1.0));
    Output.WorldNormal = TransformNormal(Input.Normal, Push);
    Output.Color = Input.Color;
    Output.Uv = Input.Uv * UnpackUvScale(Push.Flags);
    return Output;
}

// Push.Flags bits, packed by PackDrawFlags in Renderer.cpp.
static const uint DrawFlagSampleTexture = 1u;
static const uint DrawFlagMultiplyPalette = 2u;

[shader("fragment")]
float4 FragmentMain(CubeVertexOutput Input) : SV_Target0 {
    float4 Tint = UnpackRgba8(Push.TintRgba8);
    float3 Albedo = Input.Color * Tint.rgb;

    if ((Push.Flags & DrawFlagSampleTexture) != 0u) {
        float4 Sampled =
            BindlessTextures[NonUniformResourceIndex(Push.BindlessTextureIndex)].Sample(Input.Uv);
        Albedo *= Sampled.rgb;
    }

    if ((Push.Flags & DrawFlagMultiplyPalette) != 0u) {
        float4 Palette = BindlessBuffers[NonUniformResourceIndex(Push.BindlessBufferIndex)][0];
        Albedo *= Palette.rgb;
    }

    float3 LightDirection = float3(Push.NormalColumn0AndLightX.w, Push.NormalColumn1AndLightY.w,
                             Push.NormalColumn2AndLightZ.w);
    float3 LitColor = EvaluateLitSurface(Input.WorldNormal, Albedo, LightDirection);
    return float4(LitColor, Tint.a);
}
