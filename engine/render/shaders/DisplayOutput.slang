import GpuTypes;
#include "Dither.slang"

struct DisplayOutputBindings {
    SamplerState LinearClamp;
    Texture2D Source;
    Texture2D Velocity;
};
[[vk::binding(0, 3)]] ParameterBlock<DisplayOutputBindings> Pass;

[[vk::push_constant]] ConstantBuffer<DisplayOutputPushConstants> Push;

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

float3 LoadColor(int2 Texel) {
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    return Pass.Source
        .Load(int3(clamp(Texel, int2(0, 0), LastTexel), 0))
        .rgb;
}

// The history is only resampled, and so only loses detail, where the picture moves. A quarter of a pixel already costs
// nearly as much as any longer way.
float SharpnessAt(int2 Texel) {
    const float2 Velocity =
        Pass.Velocity.Load(int3(Texel, 0)).xy;
    // No previous position, so no history was resampled.
    if (any(abs(Velocity) > 1.0)) {
        return 0.0;
    }
    const float LengthPixels = length(Velocity / Push.InverseResolution);
    return Push.Sharpness * saturate(LengthPixels * 4.0);
}

// T. Lottes, "Robust Contrast Adaptive Sharpening" (AMD FidelityFX FSR 1, 2021): the strongest negative lobe that keeps
// the result between black and white, so that hard edges get little and flat detail gets much.
static const float StrongestLobe = 0.1875;

float3 Sharpen(int2 Texel) {
    const float3 Center = LoadColor(Texel);
    const float Sharpness = SharpnessAt(Texel);
    if (Sharpness <= 0.0) {
        return Center;
    }
    const float3 Up = LoadColor(Texel + int2(0, -1));
    const float3 Left = LoadColor(Texel + int2(-1, 0));
    const float3 Right = LoadColor(Texel + int2(1, 0));
    const float3 Down = LoadColor(Texel + int2(0, 1));
    const float3 Darkest = min(min(Up, Left), min(Right, Down));
    const float3 Brightest = max(max(Up, Left), max(Right, Down));
    const float3 LobeToBlack = min(Darkest, Center) / max(4.0 * Brightest, float3(1e-5));
    const float3 LobeToWhite = (1.0 - max(Brightest, Center)) / min(4.0 * Darkest - 4.0, float3(-1e-5));
    const float3 Lobes = max(-LobeToBlack, LobeToWhite);
    const float Lobe = clamp(max(Lobes.r, max(Lobes.g, Lobes.b)), -StrongestLobe, 0.0) * Sharpness;
    return saturate((Lobe * (Up + Left + Right + Down) + Center) / (4.0 * Lobe + 1.0));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    return float4(Dither(Sharpen(int2(Input.Position.xy)), uint2(Input.Position.xy), Push.DitherStep), 1.0);
}
