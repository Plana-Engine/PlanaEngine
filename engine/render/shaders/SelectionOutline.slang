import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuMaterialData> MaterialBuffers[];

[[vk::push_constant]] ConstantBuffer<SelectionOutlinePushConstants> Push;

struct MaskVertexInput {
    [[vk::location(0)]] float3 Position : POSITION;
    [[vk::location(1)]] float2 Uv0 : TEXCOORD0;
};

struct MaskVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv0 : TEXCOORD0;
};

[shader("vertex")]
MaskVertexOutput MaskVertexMain(MaskVertexInput Input) {
    MaskVertexOutput Out;
    Out.Position = mul(Push.Mvp, float4(Input.Position, 1.0));
    Out.Uv0 = Input.Uv0 * Push.UvScale;
    return Out;
}

[shader("fragment")]
float4 MaskFragmentMain(MaskVertexOutput Input) : SV_Target0 {
    if (Push.MaterialBufferBindless != 0xFFFFFFFFu) {
        GpuMaterialData Material =
            MaterialBuffers[NonUniformResourceIndex(Push.MaterialBufferBindless)]
                           [Push.MaterialIndex];
        if ((Material.MaterialFlags & MaterialFlagAlphaMask) != 0u) {
            float Alpha = BindlessTextures[NonUniformResourceIndex(Material.AlbedoBindlessIndex)]
                              .Sample(Input.Uv0)
                              .a *
                          Material.BaseColorFactor.a * Push.OutlineColor.a;
            if (Alpha < Material.GetAlphaCutoff()) {
                discard;
            }
        }
    }
    return float4(1.0, 0.0, 0.0, 1.0);
}

struct OutlineVertexOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
OutlineVertexOutput OutlineVertexMain(uint VertexId : SV_VertexID) {
    OutlineVertexOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

[shader("fragment")]
float4 OutlineFragmentMain(OutlineVertexOutput Input) : SV_Target0 {
    if (Push.MaskTextureBindless == 0xFFFFFFFFu) {
        discard;
    }

    float Center =
        BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)].SampleLevel(Input.Uv, 0.0).r;
    if (Center > 0.5) {
        discard;
    }

    const float2 Directions[8] = {
        float2(1.0, 0.0),          float2(-1.0, 0.0),
        float2(0.0, 1.0),          float2(0.0, -1.0),
        float2(0.70710678, 0.70710678),  float2(-0.70710678, 0.70710678),
        float2(0.70710678, -0.70710678), float2(-0.70710678, -0.70710678),
    };

    float MaxInner = 0.0;
    float SumOuter = 0.0;
    [unroll]
    for (int Index = 0; Index < 8; ++Index) {
        float2 UvInner = Input.Uv + Directions[Index] * Push.InverseResolution * 1.15;
        float2 UvOuter = Input.Uv + Directions[Index] * Push.InverseResolution * Push.ThicknessPixels;
        float InnerValue = BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)]
                             .SampleLevel(UvInner, 0.0)
                             .r;
        float OuterValue = BindlessTextures[NonUniformResourceIndex(Push.MaskTextureBindless)]
                             .SampleLevel(UvOuter, 0.0)
                             .r;
        MaxInner = max(MaxInner, InnerValue);
        SumOuter += OuterValue;
    }

    float Coverage = saturate(max(MaxInner, SumOuter * 0.25));
    if (Coverage <= 0.01) {
        discard;
    }

    return float4(Push.OutlineColor.rgb, Push.OutlineColor.a * Coverage);
}
