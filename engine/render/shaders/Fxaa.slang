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
    Sampler2D Src = BindlessTextures[NonUniformResourceIndex(Push.SourceTextureBindless)];
    float3 RgbM = Src.SampleLevel(Input.Uv, 0.0).rgb;
    if (Push.Enabled == 0u) {
        return float4(RgbM, 1.0);
    }

    float2 InvRes = Push.InverseResolution;
    float LumaM = SampleLuma(RgbM);
    float LumaN = SampleLuma(Src.SampleLevel(Input.Uv + float2(0.0, -InvRes.y), 0.0).rgb);
    float LumaS = SampleLuma(Src.SampleLevel(Input.Uv + float2(0.0, InvRes.y), 0.0).rgb);
    float LumaW = SampleLuma(Src.SampleLevel(Input.Uv + float2(-InvRes.x, 0.0), 0.0).rgb);
    float LumaE = SampleLuma(Src.SampleLevel(Input.Uv + float2(InvRes.x, 0.0), 0.0).rgb);

    float LumaMin = min(LumaM, min(min(LumaN, LumaS), min(LumaW, LumaE)));
    float LumaMax = max(LumaM, max(max(LumaN, LumaS), max(LumaW, LumaE)));
    float LumaRange = LumaMax - LumaMin;

    if (LumaRange < max(0.0312, LumaMax * 0.125)) {
        return float4(RgbM, 1.0);
    }

    float LumaNW = SampleLuma(Src.SampleLevel(Input.Uv + float2(-InvRes.x, -InvRes.y), 0.0).rgb);
    float LumaNE = SampleLuma(Src.SampleLevel(Input.Uv + float2(InvRes.x, -InvRes.y), 0.0).rgb);
    float LumaSW = SampleLuma(Src.SampleLevel(Input.Uv + float2(-InvRes.x, InvRes.y), 0.0).rgb);
    float LumaSE = SampleLuma(Src.SampleLevel(Input.Uv + float2(InvRes.x, InvRes.y), 0.0).rgb);

    float2 Dir;
    Dir.x = -((LumaNW + LumaNE) - (LumaSW + LumaSE));
    Dir.y = ((LumaNW + LumaSW) - (LumaNE + LumaSE));

    float DirReduce = max((LumaNW + LumaNE + LumaSW + LumaSE) * (0.25 * 0.125), 1.0 / 128.0);
    float RcpDirMin = 1.0 / (min(abs(Dir.x), abs(Dir.y)) + DirReduce);
    Dir = clamp(Dir * RcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * InvRes;

    float3 RgbA = 0.5 * (Src.SampleLevel(Input.Uv + Dir * (1.0 / 3.0 - 0.5), 0.0).rgb +
                         Src.SampleLevel(Input.Uv + Dir * (2.0 / 3.0 - 0.5), 0.0).rgb);
    float3 RgbB = RgbA * 0.5 + 0.25 * (Src.SampleLevel(Input.Uv + Dir * -0.5, 0.0).rgb +
                                       Src.SampleLevel(Input.Uv + Dir * 0.5, 0.0).rgb);
    float LumaB = SampleLuma(RgbB);
    float3 FinalRgb = (LumaB < LumaMin || LumaB > LumaMax) ? RgbA : RgbB;
    return float4(FinalRgb, 1.0);
}
