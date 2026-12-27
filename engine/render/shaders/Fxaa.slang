import GpuTypes;
#include "Dither.slang"

struct FxaaBindings {
    SamplerState LinearClamp;
    Texture2D Source;
};
[[vk::binding(0, 3)]] ParameterBlock<FxaaBindings> Pass;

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

float3 AntiAlias(float2 Uv) {
    float3 RgbM = Pass.Source.SampleLevel(Pass.LinearClamp, Uv, 0.0).rgb;

    float2 InverseResolution = Push.InverseResolution;
    float LumaM = SampleLuma(RgbM);
    float LumaN = SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(0.0, -InverseResolution.y), 0.0).rgb);
    float LumaS = SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(0.0, InverseResolution.y), 0.0).rgb);
    float LumaW = SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(-InverseResolution.x, 0.0), 0.0).rgb);
    float LumaE = SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(InverseResolution.x, 0.0), 0.0).rgb);

    float LumaMin = min(LumaM, min(min(LumaN, LumaS), min(LumaW, LumaE)));
    float LumaMax = max(LumaM, max(max(LumaN, LumaS), max(LumaW, LumaE)));
    float LumaRange = LumaMax - LumaMin;

    if (LumaRange < max(0.0312, LumaMax * 0.125)) {
        return RgbM;
    }

    float LumaNW =
        SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(-InverseResolution.x, -InverseResolution.y), 0.0).rgb);
    float LumaNE =
        SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(InverseResolution.x, -InverseResolution.y), 0.0).rgb);
    float LumaSW =
        SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(-InverseResolution.x, InverseResolution.y), 0.0).rgb);
    float LumaSE = SampleLuma(Pass.Source.SampleLevel(Pass.LinearClamp, Uv + float2(InverseResolution.x, InverseResolution.y), 0.0).rgb);

    float2 Direction;
    Direction.x = -((LumaNW + LumaNE) - (LumaSW + LumaSE));
    Direction.y = ((LumaNW + LumaSW) - (LumaNE + LumaSE));

    float DirectionReduce = max((LumaNW + LumaNE + LumaSW + LumaSE) * (0.25 * 0.125), 1.0 / 128.0);
    float RcpDirectionMin = 1.0 / (min(abs(Direction.x), abs(Direction.y)) + DirectionReduce);
    Direction = clamp(Direction * RcpDirectionMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * InverseResolution;

    float3 RgbA = 0.5 * (Pass.Source.SampleLevel(Pass.LinearClamp, Uv + Direction * (1.0 / 3.0 - 0.5), 0.0).rgb +
                         Pass.Source.SampleLevel(Pass.LinearClamp, Uv + Direction * (2.0 / 3.0 - 0.5), 0.0).rgb);
    float3 RgbB = RgbA * 0.5 + 0.25 * (Pass.Source.SampleLevel(Pass.LinearClamp, Uv + Direction * -0.5, 0.0).rgb +
                                       Pass.Source.SampleLevel(Pass.LinearClamp, Uv + Direction * 0.5, 0.0).rgb);
    float LumaB = SampleLuma(RgbB);
    float3 FinalRgb = (LumaB < LumaMin || LumaB > LumaMax) ? RgbA : RgbB;
    return FinalRgb;
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    return float4(Dither(AntiAlias(Input.Uv), uint2(Input.Position.xy), Push.DitherStep), 1.0);
}
