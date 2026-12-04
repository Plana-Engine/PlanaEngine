import PbrCommon;

struct OverlayPushConstants {
    float2 Scale;
    float2 Translate;
    uint BindlessTextureIndex;
    uint Reserved0;
    uint Reserved1;
    uint Reserved2;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<OverlayPushConstants> Push;

struct OverlayVertexInput {
    [[vk::location(0)]] float2 Position : POSITION;
    [[vk::location(1)]] float2 Uv : TEXCOORD0;
    [[vk::location(2)]] float4 Color : COLOR0;
};

struct OverlayVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
    [[vk::location(1)]] float4 Color : COLOR0;
};

[shader("vertex")]
OverlayVertexOutput VertexMain(OverlayVertexInput Input) {
    OverlayVertexOutput Out;
    Out.Position = float4(Input.Position * Push.Scale + Push.Translate, 0.0, 1.0);
    Out.Uv = Input.Uv;
    Out.Color = Input.Color;
    return Out;
}

[shader("fragment")]
float4 FragmentMain(OverlayVertexOutput Input) : SV_Target0 {
    float4 TextureColor = float4(1.0, 1.0, 1.0, 1.0);
    if (Push.BindlessTextureIndex != 0xFFFFFFFFu) {
        TextureColor = BindlessTextures[NonUniformResourceIndex(Push.BindlessTextureIndex)]
                       .SampleLevel(Input.Uv, 0.0);
    }
    return Input.Color * TextureColor;
}
