struct ToneMapPushConstants {
    uint HdrTextureBindless;
    uint ExposureBufferBindless;
    uint ToneMapOperator; // 0 = ACES, 1 = AgX, 2 = Neutral, 3 = GT (Uchimura)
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
    const float3x3 AcesInputMat = float3x3(
        0.59719, 0.35458, 0.04823,
        0.07600, 0.90834, 0.01566,
        0.02840, 0.13383, 0.83777);
    const float3x3 AcesOutputMat = float3x3(
         1.60475, -0.53108, -0.07367,
        -0.10208,  1.10813, -0.00605,
        -0.00327, -0.07276,  1.07602);

    float3 V = mul(AcesInputMat, Color);
    float3 A = V * (V + 0.0245786) - 0.000090537;
    float3 B = V * (0.983729 * V + 0.4329510) + 0.238081;
    return saturate(mul(AcesOutputMat, A / B));
}

// AgX Minimal Approximation (Troy Sobotka / Benjamin Wrensch)
float3 AgxDefaultContrastApprox(float3 X) {
    float3 X2 = X * X;
    float3 X4 = X2 * X2;
    return +15.5 * X4 * X2 - 40.14 * X4 * X + 31.96 * X4 - 6.868 * X2 * X + 0.4298 * X2 +
           0.1191 * X - 0.00232;
}

float3 ToneMapAgx(float3 Color) {
    const float3x3 AgxInsetMat = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);
    const float3x3 AgxOutsetMat = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);

    const float MinEv = -12.47393;
    const float MaxEv = 4.026069;

    float3 Val = mul(AgxInsetMat, max(Color, float3(1e-6, 1e-6, 1e-6)));
    Val = clamp(log2(Val), MinEv, MaxEv);
    Val = (Val - MinEv) / (MaxEv - MinEv);
    Val = AgxDefaultContrastApprox(Val);
    Val = mul(AgxOutsetMat, Val);
    return saturate(pow(max(Val, float3(0.0, 0.0, 0.0)), 2.2));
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

// Samples an unwrapped 3D LUT strip (LutSize slices along +X) with manual blue-slice interpolation.
float3 ApplyLutStrip(float3 SrgbColor) {
    float Size = max(Push.LutSize, 2.0);
    float3 Scaled = saturate(SrgbColor) * (Size - 1.0);
    float Slice0 = floor(Scaled.b);
    float Slice1 = min(Slice0 + 1.0, Size - 1.0);
    float SliceFrac = Scaled.b - Slice0;
    float U = (Scaled.r + 0.5) / Size;
    float V = (Scaled.g + 0.5) / Size;
    float3 A = BindlessTextures[NonUniformResourceIndex(Push.LutTextureBindless)]
                   .SampleLevel(float2((Slice0 + U) / Size, V), 0.0)
                   .rgb;
    float3 B = BindlessTextures[NonUniformResourceIndex(Push.LutTextureBindless)]
                   .SampleLevel(float2((Slice1 + U) / Size, V), 0.0)
                   .rgb;
    return lerp(A, B, SliceFrac);
}

float3 LinearToSrgb(float3 LinearCol) {
    float3 Clamped = saturate(LinearCol);
    float3 Lo = Clamped * 12.92;
    float3 Hi = 1.055 * pow(Clamped, 1.0 / 2.4) - 0.055;
    return float3((Clamped.r <= 0.0031308) ? Lo.r : Hi.r,
                  (Clamped.g <= 0.0031308) ? Lo.g : Hi.g,
                  (Clamped.b <= 0.0031308) ? Lo.b : Hi.b);
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float3 Hdr =
        BindlessTextures[NonUniformResourceIndex(Push.HdrTextureBindless)].SampleLevel(Input.Uv, 0.0).rgb;

    float Exposure = Push.ManualExposureScale;
    if (Push.UseExposureBuffer != 0u && Push.ExposureBufferBindless != 0xFFFFFFFFu) {
        Exposure = ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0];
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
        Mapped = ToneMapAgx(Exposed);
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

    float3 Srgb = LinearToSrgb(Mapped);
    if (Push.ColorGradingEnabled != 0u && Push.LutTextureBindless != 0xFFFFFFFFu) {
        Srgb = lerp(Srgb, ApplyLutStrip(Srgb), saturate(Push.LutStrength));
    }
    return float4(Srgb, 1.0);
}
