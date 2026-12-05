struct TaaPushConstants {
    uint CurrentHdrBindless;
    uint PreviousHistoryBindless;
    uint VelocityBindless;
    uint ResetHistory;
    float2 InverseResolution;
    float BlendFactor;
    // Particle coverage of this frame (Particles.slang output 1), 0xFFFFFFFF = none.
    uint ReactiveBindless;
};

// Where particles cover the pixel fully, this share of the history is replaced by the current frame: particles
// write no motion vectors, so the history behind a moving spark is the wrong place and would leave a trail.
static const float ReactiveCurrentWeight = 0.75;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<TaaPushConstants> Push;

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

float3 RgbToYCoCg(float3 C) {
    return float3(0.25 * C.r + 0.5 * C.g + 0.25 * C.b, 0.5 * C.r - 0.5 * C.b,
                  -0.25 * C.r + 0.5 * C.g - 0.25 * C.b);
}

float3 YCoCgToRgb(float3 Ycc) {
    float YMinusCg = Ycc.x - Ycc.z;
    return max(float3(YMinusCg + Ycc.y, Ycc.x + Ycc.z, YMinusCg - Ycc.y), float3(0.0, 0.0, 0.0));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float4 CurrentRaw =
        BindlessTextures[NonUniformResourceIndex(Push.CurrentHdrBindless)].SampleLevel(Input.Uv, 0.0);
    float3 CurrentRgb = max(CurrentRaw.rgb, float3(0.0, 0.0, 0.0));
    if (any(isnan(CurrentRgb)) || any(isinf(CurrentRgb))) {
        CurrentRgb = float3(0.0, 0.0, 0.0);
    }

    if (Push.ResetHistory != 0u || Push.PreviousHistoryBindless == 0xFFFFFFFFu) {
        return float4(CurrentRgb, 1.0);
    }

    float2 Velocity =
        BindlessTextures[NonUniformResourceIndex(Push.VelocityBindless)].SampleLevel(Input.Uv, 0.0).xy;
    if (any(isnan(Velocity)) || any(isinf(Velocity))) {
        return float4(CurrentRgb, 1.0);
    }

    float2 PreviousUv = Input.Uv - Velocity;
    if (PreviousUv.x < 0.0 || PreviousUv.x > 1.0 || PreviousUv.y < 0.0 || PreviousUv.y > 1.0) {
        return float4(CurrentRgb, 1.0);
    }

    float3 M1 = float3(0.0, 0.0, 0.0);
    float3 M2 = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 SampleUv = Input.Uv + float2(float(Dx), float(Dy)) * Push.InverseResolution;
            float3 Neighbor = max(BindlessTextures[NonUniformResourceIndex(Push.CurrentHdrBindless)]
                                      .SampleLevel(SampleUv, 0.0)
                                      .rgb,
                                  float3(0.0, 0.0, 0.0));
            if (any(isnan(Neighbor)) || any(isinf(Neighbor))) {
                Neighbor = CurrentRgb;
            }
            float3 Ycc = RgbToYCoCg(Neighbor);
            float W = 1.0 / (1.0 + max(Ycc.x, 0.0));
            M1 += Ycc * W;
            M2 += (Ycc * Ycc) * W;
            WeightSum += W;
        }
    }

    float InverseWeight = 1.0 / max(WeightSum, 1e-5);
    float3 Mean = M1 * InverseWeight;
    float3 StdDev = sqrt(max(M2 * InverseWeight - Mean * Mean, float3(0.0, 0.0, 0.0)));
    float3 BoxMin = Mean - StdDev * 1.25;
    float3 BoxMax = Mean + StdDev * 1.25;

    float3 HistoryRgb = max(BindlessTextures[NonUniformResourceIndex(Push.PreviousHistoryBindless)]
                                .SampleLevel(PreviousUv, 0.0)
                                .rgb,
                            float3(0.0, 0.0, 0.0));
    if (any(isnan(HistoryRgb)) || any(isinf(HistoryRgb))) {
        return float4(CurrentRgb, 1.0);
    }
    float3 ClampedHistory = YCoCgToRgb(clamp(RgbToYCoCg(HistoryRgb), BoxMin, BoxMax));

    float WCurrent = 1.0 / (1.0 + max(dot(CurrentRgb, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float WHist = 1.0 / (1.0 + max(dot(ClampedHistory, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float MotionLength = length(Velocity / max(Push.InverseResolution, float2(1e-5, 1e-5)));
    float Alpha = clamp(Push.BlendFactor + saturate(MotionLength * 0.05) * 0.25, 0.05, 0.5);
    float Blend = (Alpha * WCurrent) / max((1.0 - Alpha) * WHist + Alpha * WCurrent, 1e-5);
    if (Push.ReactiveBindless != 0xFFFFFFFFu) {
        float Reactive =
            saturate(BindlessTextures[NonUniformResourceIndex(Push.ReactiveBindless)].SampleLevel(Input.Uv, 0.0).r);
        Blend = lerp(Blend, 1.0, Reactive * ReactiveCurrentWeight);
    }
    float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);
    return float4(Resolved, 1.0);
}
