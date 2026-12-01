// Multi-level mip-chain Dual-Kawase bloom.
//   Mode 0: soft-knee threshold prefilter + Dual-Kawase downsample (HDR -> Down[0], half res)
//   Mode 1: Dual-Kawase downsample (Down[i] -> Down[i + 1])
//   Mode 2: Dual-Kawase upsample + mip-chain accumulate (Up[i] = Down[i] + Scatter * Up[i + 1])

struct BloomPushConstants {
    uint SourceTextureBindless;
    uint AddTextureBindless;
    uint ExposureBufferBindless;
    uint Mode;
    float2 SourceTexelSize;
    float Threshold;
    float SoftKnee;
    float Scatter;
    float Reserved0;
    float Reserved1;
    float Reserved2;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<float> ExposureBuffers[];

[[vk::push_constant]] ConstantBuffer<BloomPushConstants> Push;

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

float3 SampleSource(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.SourceTextureBindless)].SampleLevel(Uv, 0.0).rgb;
}

float3 KawaseDownsample(float2 Uv) {
    float2 HalfPixel = Push.SourceTexelSize * 0.5;
    float3 Sum = SampleSource(Uv) * 4.0;
    Sum += SampleSource(Uv - HalfPixel);
    Sum += SampleSource(Uv + HalfPixel);
    Sum += SampleSource(Uv + float2(HalfPixel.x, -HalfPixel.y));
    Sum += SampleSource(Uv - float2(HalfPixel.x, -HalfPixel.y));
    return Sum / 8.0;
}

float3 KawaseUpsample(float2 Uv) {
    float2 HalfPixel = Push.SourceTexelSize * 0.5;
    float3 Sum = SampleSource(Uv + float2(-HalfPixel.x * 2.0, 0.0));
    Sum += SampleSource(Uv + float2(-HalfPixel.x, HalfPixel.y)) * 2.0;
    Sum += SampleSource(Uv + float2(0.0, HalfPixel.y * 2.0));
    Sum += SampleSource(Uv + float2(HalfPixel.x, HalfPixel.y)) * 2.0;
    Sum += SampleSource(Uv + float2(HalfPixel.x * 2.0, 0.0));
    Sum += SampleSource(Uv + float2(HalfPixel.x, -HalfPixel.y)) * 2.0;
    Sum += SampleSource(Uv + float2(0.0, -HalfPixel.y * 2.0));
    Sum += SampleSource(Uv + float2(-HalfPixel.x, -HalfPixel.y)) * 2.0;
    return Sum / 12.0;
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    if (Push.Mode == 0u) {
        float3 Color = min(KawaseDownsample(Input.Uv), float3(64.0, 64.0, 64.0));
        float Exposure = 1.0;
        if (Push.ExposureBufferBindless != 0xFFFFFFFFu) {
            Exposure = ExposureBuffers[NonUniformResourceIndex(Push.ExposureBufferBindless)][0];
        }
        // Soft-knee threshold evaluated on exposed brightness; output stays scene-referred.
        float Brightness = max(Color.r, max(Color.g, Color.b)) * Exposure;
        float Knee = max(Push.Threshold * Push.SoftKnee, 1e-4);
        float Soft = clamp(Brightness - Push.Threshold + Knee, 0.0, 2.0 * Knee);
        Soft = Soft * Soft / (4.0 * Knee);
        float Contribution = max(Soft, Brightness - Push.Threshold) / max(Brightness, 1e-4);
        return float4(Color * saturate(Contribution), 1.0);
    }
    if (Push.Mode == 1u) {
        return float4(KawaseDownsample(Input.Uv), 1.0);
    }

    float3 Up = KawaseUpsample(Input.Uv) * Push.Scatter;
    if (Push.AddTextureBindless != 0xFFFFFFFFu) {
        Up += BindlessTextures[NonUniformResourceIndex(Push.AddTextureBindless)]
                  .SampleLevel(Input.Uv, 0.0)
                  .rgb;
    }
    return float4(Up, 1.0);
}
