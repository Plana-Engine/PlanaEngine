struct FxaaPushConstants {
    uint SourceTextureBindless;
    uint Enabled;
    float2 InverseResolution;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<FxaaPushConstants> Push;

struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput VertexMain(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float SampleLuma(float3 Rgb) {
    return dot(Rgb, float3(0.299, 0.587, 0.114));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    Sampler2D Source = BindlessTextures[NonUniformResourceIndex(Push.SourceTextureBindless)];
    float3 RgbM = Source.SampleLevel(Input.Uv, 0.0).rgb;
    if (Push.Enabled == 0u) {
        return float4(RgbM, 1.0);
    }

    float2 InverseResolution = Push.InverseResolution;
    float LumaM = SampleLuma(RgbM);
    float LumaN = SampleLuma(Source.SampleLevel(Input.Uv + float2(0.0, -InverseResolution.y), 0.0).rgb);
    float LumaS = SampleLuma(Source.SampleLevel(Input.Uv + float2(0.0, InverseResolution.y), 0.0).rgb);
    float LumaW = SampleLuma(Source.SampleLevel(Input.Uv + float2(-InverseResolution.x, 0.0), 0.0).rgb);
    float LumaE = SampleLuma(Source.SampleLevel(Input.Uv + float2(InverseResolution.x, 0.0), 0.0).rgb);

    float LumaMin = min(LumaM, min(min(LumaN, LumaS), min(LumaW, LumaE)));
    float LumaMax = max(LumaM, max(max(LumaN, LumaS), max(LumaW, LumaE)));
    float LumaRange = LumaMax - LumaMin;

    if (LumaRange < max(0.0312, LumaMax * 0.125)) {
        return float4(RgbM, 1.0);
    }

    float LumaNW =
        SampleLuma(Source.SampleLevel(Input.Uv + float2(-InverseResolution.x, -InverseResolution.y), 0.0).rgb);
    float LumaNE =
        SampleLuma(Source.SampleLevel(Input.Uv + float2(InverseResolution.x, -InverseResolution.y), 0.0).rgb);
    float LumaSW =
        SampleLuma(Source.SampleLevel(Input.Uv + float2(-InverseResolution.x, InverseResolution.y), 0.0).rgb);
    float LumaSE = SampleLuma(Source.SampleLevel(Input.Uv + float2(InverseResolution.x, InverseResolution.y), 0.0).rgb);

    float2 Direction;
    Direction.x = -((LumaNW + LumaNE) - (LumaSW + LumaSE));
    Direction.y = ((LumaNW + LumaSW) - (LumaNE + LumaSE));

    float DirectionReduce = max((LumaNW + LumaNE + LumaSW + LumaSE) * (0.25 * 0.125), 1.0 / 128.0);
    float RcpDirectionMin = 1.0 / (min(abs(Direction.x), abs(Direction.y)) + DirectionReduce);
    Direction = clamp(Direction * RcpDirectionMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * InverseResolution;

    float3 RgbA = 0.5 * (Source.SampleLevel(Input.Uv + Direction * (1.0 / 3.0 - 0.5), 0.0).rgb +
                         Source.SampleLevel(Input.Uv + Direction * (2.0 / 3.0 - 0.5), 0.0).rgb);
    float3 RgbB = RgbA * 0.5 + 0.25 * (Source.SampleLevel(Input.Uv + Direction * -0.5, 0.0).rgb +
                                       Source.SampleLevel(Input.Uv + Direction * 0.5, 0.0).rgb);
    float LumaB = SampleLuma(RgbB);
    float3 FinalRgb = (LumaB < LumaMin || LumaB > LumaMax) ? RgbA : RgbB;
    return float4(FinalRgb, 1.0);
}
