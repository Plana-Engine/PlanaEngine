#include "LocalExposureGrid.slang"
#include "ToneCurves.slang"

struct ToneMapPushConstants {
    uint HdrTextureBindless;
    uint ExposureBufferBindless;
    uint ToneMapOperator;
    uint ToneCurveBufferBindless;
    uint LocalExposureGridBindless;
    float BloomIntensity;
    uint BloomTextureBindless;
    uint LutTextureBindless;
    float4 ShadowTintAndPivot;
    float4 MidtoneTintAndPivot;
    float4 HighlightTintAndSaturation;
    float Contrast;
    float LutStrength;
    float LutSize;
    uint ColorGradingEnabled;
    uint TonyLutBindless;
    uint DiffusionTextureBindless;
    float DiffusionStrength;
    float DiffusionGlowScale;
    float VignetteStrength;
    float VignetteStartFraction;
    float FilmGrainStrength;
    uint FrameIndex;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<float> ExposureBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float2> LocalExposureGrids[];
[[vk::binding(1, 0)]] StructuredBuffer<ToneCurveSettings> ToneCurveBuffers[];

[[vk::push_constant]] ConstantBuffer<ToneMapPushConstants> Push;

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

float SampleLocalExposure(float2 Uv, float Ev) {
    const float3 Position = float3(Uv * float2(LocalExposureGridSize.xy) - 0.5, EvToLocalExposureSlice(Ev));
    const float3 Lower = floor(Position);
    const float3 Fraction = Position - Lower;
    float2 Sum = float2(0.0, 0.0);
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const uint3 Bits = uint3(Corner & 1u, (Corner >> 1u) & 1u, (Corner >> 2u) & 1u);
        const uint3 Cell = uint3(clamp(int3(Lower) + int3(Bits), int3(0, 0, 0), int3(LocalExposureGridSize) - 1));
        const float3 Weights = lerp(1.0 - Fraction, Fraction, float3(Bits));
        Sum += LocalExposureGrids[NonUniformResourceIndex(Push.LocalExposureGridBindless)][LocalExposureCell(
                   Cell.xy, Cell.z)] *
               (Weights.x * Weights.y * Weights.z);
    }
    return exp2(Sum.x / max(Sum.y, 1e-6));
}

float3 ApplyColorGrading(float3 Color) {
    float Luma = dot(Color, float3(0.2126, 0.7152, 0.0722));
    float ShadowPivot = max(Push.ShadowTintAndPivot.w, 1e-3);
    float HighlightPivot = max(Push.MidtoneTintAndPivot.w, ShadowPivot + 1e-3);
    float ShadowWeight = 1.0 - smoothstep(0.0, ShadowPivot * 2.0, Luma);
    float HighlightWeight = smoothstep(HighlightPivot, 1.0, Luma);
    float MidWeight = saturate(1.0 - ShadowWeight - HighlightWeight);
    float3 Tint = Push.ShadowTintAndPivot.rgb * ShadowWeight + Push.MidtoneTintAndPivot.rgb * MidWeight +
                  Push.HighlightTintAndSaturation.rgb * HighlightWeight;
    float3 Graded = Color * Tint;

    float GradedLuma = dot(Graded, float3(0.2126, 0.7152, 0.0722));
    Graded = lerp(float3(GradedLuma, GradedLuma, GradedLuma), Graded, Push.HighlightTintAndSaturation.w);
    Graded = (Graded - 0.18) * Push.Contrast + 0.18;
    return saturate(Graded);
}

float3 ApplyLutStrip(float3 SrgbColor) {
    return SampleLutStrip(Push.LutTextureBindless, max(Push.LutSize, 2.0), SrgbColor);
}

float3 LinearToSrgb(float3 LinearCol) {
    float3 Clamped = saturate(LinearCol);
    float3 Low = Clamped * 12.92;
    float3 High = 1.055 * pow(Clamped, 1.0 / 2.4) - 0.055;
    return float3((Clamped.r <= 0.0031308) ? Low.r : High.r,
                  (Clamped.g <= 0.0031308) ? Low.g : High.g,
                  (Clamped.b <= 0.0031308) ? Low.b : High.b);
}

float VignetteFactor(float2 Uv) {
    float Distance = length(Uv - 0.5) * 1.41421356;
    return 1.0 - Push.VignetteStrength * smoothstep(Push.VignetteStartFraction, 1.0, Distance);
}

float GrainNoise(uint2 Pixel, uint Frame) {
    uint State = Pixel.x * 1973u + Pixel.y * 9277u + Frame * 26699u;
    State = State * 747796405u + 2891336453u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    Word = (Word >> 22u) ^ Word;
    return float(Word) * (1.0 / 4294967296.0) - 0.5;
}

float3 ApplyFilmGrain(float3 Srgb, uint2 Pixel) {
    float Luma = dot(Srgb, float3(0.2126, 0.7152, 0.0722));
    float Grain = GrainNoise(Pixel, Push.FrameIndex) * Push.FilmGrainStrength * (1.0 - 0.7 * Luma);
    return saturate(Srgb + Grain);
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float3 Hdr =
        BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Input.Uv, 0.0).rgb;

    float Exposure = 1.0;
    if (Push.ExposureBufferBindless != 0xFFFFFFFFu) {
        Exposure = ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0];
    }
    if (Push.LocalExposureGridBindless != 0xFFFFFFFFu) {
        Hdr *= SampleLocalExposure(Input.Uv, ExposedEv(Hdr * Exposure));
    }

    if (Push.DiffusionTextureBindless != 0xFFFFFFFFu) {
        float3 Glow = BindlessTextures[NonUniformResourceIndex(Push.DiffusionTextureBindless)]
                          .SampleLevel(Input.Uv, 0.0)
                          .rgb *
                      Push.DiffusionGlowScale;
        Hdr += Push.DiffusionStrength * max(Glow - Hdr, float3(0.0, 0.0, 0.0));
    }

    if (Push.BloomTextureBindless != 0xFFFFFFFFu) {
        Hdr += BindlessTextures[NonUniformResourceIndex(Push.BloomTextureBindless)]
                   .SampleLevel(Input.Uv, 0.0)
                   .rgb *
               Push.BloomIntensity;
    }

    float3 Exposed = Hdr * Exposure;
    const ToneCurveSettings Curve =
        ToneCurveBuffers[NonUniformResourceIndex(Push.ToneCurveBufferBindless)][0];
    float3 Mapped = ApplyToneMapper(Exposed, Push.ToneMapOperator, Curve, Push.TonyLutBindless);

    if (Push.ColorGradingEnabled != 0u) {
        Mapped = ApplyColorGrading(Mapped);
    }
    if (Push.VignetteStrength > 0.0) {
        Mapped *= VignetteFactor(Input.Uv);
    }

    float3 Srgb = LinearToSrgb(Mapped);
    if (Push.ColorGradingEnabled != 0u && Push.LutTextureBindless != 0xFFFFFFFFu) {
        Srgb = lerp(Srgb, ApplyLutStrip(Srgb), saturate(Push.LutStrength));
    }
    if (Push.FilmGrainStrength > 0.0) {
        Srgb = ApplyFilmGrain(Srgb, uint2(Input.Position.xy));
    }
    return float4(Srgb, 1.0);
}
