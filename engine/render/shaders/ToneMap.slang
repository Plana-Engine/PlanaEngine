struct ToneMapPushConstants {
    uint HdrTextureBindless;
    uint ExposureBufferBindless;
    // 0 = ACES, 1 = AgX, 2 = Neutral, 3 = GT (Uchimura), 4 = AgX Punchy, 5 = GT7, 6 = Tony McMapface
    uint ToneMapOperator;
    uint UseExposureBuffer;
    float ManualExposureScale;
    float BloomIntensity;
    uint BloomTextureBindless; // 0xFFFFFFFF = bloom disabled
    uint LutTextureBindless;   // 0xFFFFFFFF = no 3D LUT (unwrapped LutSize^2 x LutSize strip)
    float4 ShadowTintAndPivot;    // rgb = shadow tint, w = shadow/midtone pivot
    float4 MidtoneTintAndPivot;   // rgb = midtone tint, w = midtone/highlight pivot
    float4 HighlightTintAndSaturation; // rgb = highlight tint, w = saturation
    float Contrast;
    float LutStrength;
    float LutSize;
    uint ColorGradingEnabled;
    uint TonyLutBindless; // 0xFFFFFFFF = Tony McMapface LUT not loaded (falls back to Neutral)
    uint DiffusionTextureBindless; // 0xFFFFFFFF = bloom diffusion off
    float DiffusionStrength;       // 0..1 blend toward the glow where it is brighter than the frame
    float DiffusionGlowScale;      // 1 / sum of the chain's mip weights, so the glow keeps the frame's average
    float VignetteStrength;        // 0 = off, 1 = black corners
    float VignetteStartFraction;   // where the darkening starts: 0 = center, 1 = corners
    float FilmGrainStrength;       // 0 = off; grain amplitude in display values
    uint FrameIndex;               // changes the grain every frame
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<float> ExposureBuffers[];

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

// ACES Fitted (Stephen Hill RRT + ODT fit)
float3 ToneMapAces(float3 Color) {
    const float3x3 AcesInputMatrix = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777);
    const float3x3 AcesOutputMatrix = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602);

    float3 V = mul(AcesInputMatrix, Color);
    float3 A = V * (V + 0.0245786) - 0.000090537;
    float3 B = V * (0.983729 * V + 0.4329510) + 0.238081;
    return saturate(mul(AcesOutputMatrix, A / B));
}

// AgX Minimal Approximation (Troy Sobotka / Benjamin Wrensch)
float3 AgxDefaultContrastApprox(float3 X) {
    float3 X2 = X * X;
    float3 X4 = X2 * X2;
    return +15.5 * X4 * X2 - 40.14 * X4 * X + 31.96 * X4 - 6.868 * X2 * X + 0.4298 * X2 +
           0.1191 * X - 0.00232;
}

// Applies the AgX "Punchy" look (Sobotka's minimal look values) in AgX log space before the outset.
float3 AgxPunchyLook(float3 Value) {
    const float Power = 1.35;
    const float Saturation = 1.4;
    Value = pow(max(Value, float3(0.0, 0.0, 0.0)), float3(Power, Power, Power));
    float Luma = dot(Value, float3(0.2126, 0.7152, 0.0722));
    return Luma + Saturation * (Value - Luma);
}

float3 ToneMapAgx(float3 Color, bool Punchy) {
    const float3x3 AgxInsetMatrix = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);
    const float3x3 AgxOutsetMatrix = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);

    const float MinEv = -12.47393;
    const float MaxEv = 4.026069;

    float3 Value = mul(AgxInsetMatrix, max(Color, float3(1e-6, 1e-6, 1e-6)));
    Value = clamp(log2(Value), MinEv, MaxEv);
    Value = (Value - MinEv) / (MaxEv - MinEv);
    Value = AgxDefaultContrastApprox(Value);
    if (Punchy) {
        Value = AgxPunchyLook(Value);
    }
    Value = mul(AgxOutsetMatrix, Value);
    return saturate(pow(max(Value, float3(0.0, 0.0, 0.0)), 2.2));
}

// Khronos PBR Neutral Tone Mapper
float3 ToneMapKhronosNeutral(float3 Color) {
    const float StartCompression = 0.8 - 0.04;
    const float Desaturation = 0.15;

    float X = min(Color.r, min(Color.g, Color.b));
    float Offset = (X < 0.08) ? (X - 6.25 * X * X) : 0.04;
    Color -= Offset;

    float Peak = max(Color.r, max(Color.g, Color.b));
    if (Peak < StartCompression) {
        return saturate(Color);
    }

    const float D = 1.0 - StartCompression;
    float NewPeak = 1.0 - D * D / (Peak + D - StartCompression);
    Color *= NewPeak / max(Peak, 1e-6);

    float G = 1.0 - 1.0 / (Desaturation * (Peak - NewPeak) + 1.0);
    return saturate(lerp(Color, float3(NewPeak, NewPeak, NewPeak), G));
}

// Gran Turismo (Hajime Uchimura) tone curve: linear mid section keeps flat anime colors intact.
float3 ToneMapGt(float3 Color) {
    const float MaxBrightness = 1.0;
    const float ContrastA = 1.0;
    const float LinearStart = 0.22;
    const float LinearLength = 0.4;
    const float BlackTightness = 1.33;
    const float Pedestal = 0.0;

    float L0 = ((MaxBrightness - LinearStart) * LinearLength) / ContrastA;
    float S0 = LinearStart + L0;
    float S1 = LinearStart + ContrastA * L0;
    float C2 = (ContrastA * MaxBrightness) / (MaxBrightness - S1);
    float Cp = -C2 / MaxBrightness;

    float3 X = max(Color, float3(0.0, 0.0, 0.0));
    float3 W0 = 1.0 - smoothstep(float3(0.0, 0.0, 0.0), float3(LinearStart, LinearStart, LinearStart), X);
    float3 W2 = step(float3(S0, S0, S0), X);
    float3 W1 = 1.0 - W0 - W2;

    float3 Toe = LinearStart * pow(X / LinearStart, float3(BlackTightness, BlackTightness, BlackTightness)) +
                 Pedestal;
    float3 Linear = LinearStart + ContrastA * (X - LinearStart);
    float3 Shoulder = MaxBrightness - (MaxBrightness - S1) * exp(Cp * (X - S0));
    return saturate(Toe * W0 + Linear * W1 + Shoulder * W2);
}

// ---------------------------------------------------------------------------------------------
// GT7 tone mapping (Polyphony Digital, SIGGRAPH 2025 "Physically Based Shading" course sample,
// gt7_tone_mapping.cpp). MIT License, Copyright (c) 2025 Polyphony Digital Inc.
// SDR configuration: 250-nit paper white, ICtCp chroma mapping, blend 0.6, fade 0.98..1.16.
// GT7 measures frame-buffer values as 1.0 = 100 nits; Plana's exposure puts diffuse white near
// 1.0, so the input is scaled by PaperWhite / 100 (mid-tones pass through 1:1).
// ---------------------------------------------------------------------------------------------
static const float Gt7ReferenceLuminance = 100.0;
static const float Gt7PaperWhiteNits = 250.0;

float Gt7EotfSt2084(float N) {
    const float M1 = 0.1593017578125;
    const float M2 = 78.84375;
    const float C1 = 0.8359375;
    const float C2 = 18.8515625;
    const float C3 = 18.6875;
    float NP = pow(saturate(N), 1.0 / M2);
    float L = max(NP - C1, 0.0) / max(C2 - C3 * NP, 1e-6);
    return pow(max(L, 0.0), 1.0 / M1) * (10000.0 / Gt7ReferenceLuminance);
}

float Gt7InverseEotfSt2084(float V) {
    const float M1 = 0.1593017578125;
    const float M2 = 78.84375;
    const float C1 = 0.8359375;
    const float C2 = 18.8515625;
    const float C3 = 18.6875;
    float Y = max(V * Gt7ReferenceLuminance, 0.0) / 10000.0;
    float Ym = pow(Y, M1);
    return exp2(M2 * (log2(C1 + C2 * Ym) - log2(1.0 + C3 * Ym)));
}

float3 Gt7Rgb2020ToICtCp(float3 Rgb) {
    float L = (Rgb.r * 1688.0 + Rgb.g * 2146.0 + Rgb.b * 262.0) / 4096.0;
    float M = (Rgb.r * 683.0 + Rgb.g * 2951.0 + Rgb.b * 462.0) / 4096.0;
    float S = (Rgb.r * 99.0 + Rgb.g * 309.0 + Rgb.b * 3688.0) / 4096.0;
    float LPq = Gt7InverseEotfSt2084(L);
    float MPq = Gt7InverseEotfSt2084(M);
    float SPq = Gt7InverseEotfSt2084(S);
    return float3((2048.0 * LPq + 2048.0 * MPq) / 4096.0,
                  (6610.0 * LPq - 13613.0 * MPq + 7003.0 * SPq) / 4096.0,
                  (17933.0 * LPq - 17390.0 * MPq - 543.0 * SPq) / 4096.0);
}

float3 Gt7ICtCpToRgb2020(float3 Ictcp) {
    float L = Gt7EotfSt2084(Ictcp.x + 0.00860904 * Ictcp.y + 0.11103 * Ictcp.z);
    float M = Gt7EotfSt2084(Ictcp.x - 0.00860904 * Ictcp.y - 0.11103 * Ictcp.z);
    float S = Gt7EotfSt2084(Ictcp.x + 0.560031 * Ictcp.y - 0.320627 * Ictcp.z);
    return max(float3(3.43661 * L - 2.50645 * M + 0.0698454 * S,
                      -0.79133 * L + 1.98360 * M - 0.192271 * S,
                      -0.0259499 * L - 0.0989137 * M + 1.12486 * S),
               float3(0.0, 0.0, 0.0));
}

float Gt7Curve(float X, float Peak) {
    const float Alpha = 0.25;
    const float MidPoint = 0.538;
    const float LinearSection = 0.444;
    const float ToeStrength = 1.280;
    const float K = (LinearSection - 1.0) / (Alpha - 1.0);
    const float KA = Peak * LinearSection + Peak * K;
    const float KB = -Peak * K * exp(LinearSection / K);
    const float KC = -1.0 / (K * Peak);
    if (X < 0.0) {
        return 0.0;
    }
    if (X < LinearSection * Peak) {
        float WeightLinear = smoothstep(0.0, MidPoint, X);
        float Toe = MidPoint * pow(X / MidPoint, ToeStrength);
        return lerp(Toe, X, WeightLinear);
    }
    return KA + KB * exp(X * KC);
}

float3 ToneMapGt7(float3 Color) {
    const float3x3 Rec709ToRec2020 = float3x3(
        0.627404, 0.329282, 0.0433136,
        0.069097, 0.919541, 0.0113612,
        0.0163916, 0.0880132, 0.895595);
    const float3x3 Rec2020ToRec709 = float3x3(
         1.660496, -0.587656, -0.072840,
        -0.124547,  1.132900, -0.008352,
        -0.018154, -0.100597,  1.118751);
    const float BlendRatio = 0.6;
    const float FadeStart = 0.98;
    const float FadeEnd = 1.16;

    const float Peak = Gt7PaperWhiteNits / Gt7ReferenceLuminance;
    float3 Rgb = mul(Rec709ToRec2020, max(Color, float3(0.0, 0.0, 0.0)) * Peak);
    float PeakI = Gt7Rgb2020ToICtCp(float3(Peak, Peak, Peak)).x;
    float3 Ucs = Gt7Rgb2020ToICtCp(Rgb);
    float3 Skewed = float3(Gt7Curve(Rgb.r, Peak), Gt7Curve(Rgb.g, Peak), Gt7Curve(Rgb.b, Peak));
    float3 SkewedUcs = Gt7Rgb2020ToICtCp(Skewed);
    float ChromaScale = 1.0 - smoothstep(FadeStart, FadeEnd, Ucs.x / max(PeakI, 1e-8));
    float3 Scaled = Gt7ICtCpToRgb2020(float3(SkewedUcs.x, Ucs.y * ChromaScale, Ucs.z * ChromaScale));
    float3 Blended = lerp(Skewed, Scaled, BlendRatio);
    return saturate(mul(Rec2020ToRec709, min(Blended, float3(Peak, Peak, Peak)) / Peak));
}

// Samples an unwrapped 3D LUT strip (Size slices of Size x Size along +X) at a [0,1]^3 coordinate,
// aligned to texel centers, with manual interpolation between the two blue slices.
float3 SampleLutStrip(uint LutBindless, float Size, float3 Coordinate) {
    float3 Scaled = saturate(Coordinate) * (Size - 1.0);
    float Slice0 = floor(Scaled.b);
    float Slice1 = min(Slice0 + 1.0, Size - 1.0);
    float SliceFraction = Scaled.b - Slice0;
    float U = (Scaled.r + 0.5) / Size;
    float V = (Scaled.g + 0.5) / Size;
    float3 A = BindlessTextures[NonUniformResourceIndex(LutBindless)]
                   .SampleLevel(float2((Slice0 + U) / Size, V), 0.0)
                   .rgb;
    float3 B = BindlessTextures[NonUniformResourceIndex(LutBindless)]
                   .SampleLevel(float2((Slice1 + U) / Size, V), 0.0)
                   .rgb;
    return lerp(A, B, SliceFraction);
}

// Tony McMapface (https://github.com/h3r2tic/tony-mc-mapface, Copyright (c) 2023 Tomasz Stachowiak, used under
// the MIT license; TonyMcMapface.dds is its unmodified LUT): 48^3 LUT indexed by x / (x + 1),
// output is linear BT.709.
static const float TonyLutSize = 48.0;

float3 ToneMapTonyMcMapface(float3 Color) {
    float3 X = max(Color, float3(0.0, 0.0, 0.0));
    return SampleLutStrip(Push.TonyLutBindless, TonyLutSize, X / (X + 1.0));
}

// Stylized Shadow / Midtone / Highlight tints + saturation + contrast in display-linear space.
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

// Darkens toward the corners: 0 closer than VignetteStartFraction, VignetteStrength at the corners (distance 1).
float VignetteFactor(float2 Uv) {
    float Distance = length(Uv - 0.5) * 1.41421356;
    return 1.0 - Push.VignetteStrength * smoothstep(Push.VignetteStartFraction, 1.0, Distance);
}

// PCG hash (Jarzynski & Olano 2020) of the pixel and the frame: uniform in [-0.5, 0.5).
float GrainNoise(uint2 Pixel, uint Frame) {
    uint State = Pixel.x * 1973u + Pixel.y * 9277u + Frame * 26699u;
    State = State * 747796405u + 2891336453u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    Word = (Word >> 22u) ^ Word;
    return float(Word) * (1.0 / 4294967296.0) - 0.5;
}

// Monochrome grain on the display image, strongest in the shadows and midtones and fading in the highlights.
float3 ApplyFilmGrain(float3 Srgb, uint2 Pixel) {
    float Luma = dot(Srgb, float3(0.2126, 0.7152, 0.0722));
    float Grain = GrainNoise(Pixel, Push.FrameIndex) * Push.FilmGrainStrength * (1.0 - 0.7 * Luma);
    return saturate(Srgb + Grain);
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float3 Hdr =
        BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Input.Uv, 0.0).rgb;

    float Exposure = Push.ManualExposureScale;
    if (Push.UseExposureBuffer != 0u && Push.ExposureBufferBindless != 0xFFFFFFFFu) {
        Exposure = ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0];
    }

    // Bloom diffusion: lighten toward the wide unthresholded glow. A pixel already brighter than its surroundings
    // keeps its value, darker neighbors of lit areas pick up a soft halo, so the frame never gets darker.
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
    float3 Mapped;
    if (Push.ToneMapOperator == 1u) {
        Mapped = ToneMapAgx(Exposed, false);
    } else if (Push.ToneMapOperator == 4u) {
        Mapped = ToneMapAgx(Exposed, true);
    } else if (Push.ToneMapOperator == 5u) {
        Mapped = ToneMapGt7(Exposed);
    } else if (Push.ToneMapOperator == 6u) {
        Mapped = (Push.TonyLutBindless != 0xFFFFFFFFu) ? saturate(ToneMapTonyMcMapface(Exposed))
                                                       : ToneMapKhronosNeutral(Exposed);
    } else if (Push.ToneMapOperator == 2u) {
        Mapped = ToneMapKhronosNeutral(Exposed);
    } else if (Push.ToneMapOperator == 3u) {
        Mapped = ToneMapGt(Exposed);
    } else {
        Mapped = ToneMapAces(Exposed);
    }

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
