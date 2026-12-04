struct TaaPushConstants {
    uint CurrentHdrBindless;
    uint PreviousHistoryBindless;
    uint VelocityBindless;
    uint ResetHistory;
    float2 InverseResolution;
    float BlendFactor;
    float Reserved0;
};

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
    float Tmp = Ycc.x - Ycc.z;
    return max(float3(Tmp + Ycc.y, Ycc.x + Ycc.z, Tmp - Ycc.y), float3(0.0, 0.0, 0.0));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    float4 CurrRaw =
        BindlessTextures[NonUniformResourceIndex(Push.CurrentHdrBindless)].SampleLevel(Input.Uv, 0.0);
    float3 CurrRgb = max(CurrRaw.rgb, float3(0.0, 0.0, 0.0));
    if (any(isnan(CurrRgb)) || any(isinf(CurrRgb))) {
        CurrRgb = float3(0.0, 0.0, 0.0);
    }

    if (Push.ResetHistory != 0u || Push.PreviousHistoryBindless == 0xFFFFFFFFu) {
        return float4(CurrRgb, 1.0);
    }

    float2 Velocity =
        BindlessTextures[NonUniformResourceIndex(Push.VelocityBindless)].SampleLevel(Input.Uv, 0.0).xy;
    if (any(isnan(Velocity)) || any(isinf(Velocity))) {
        return float4(CurrRgb, 1.0);
    }

    float2 PrevUv = Input.Uv - Velocity;
    if (PrevUv.x < 0.0 || PrevUv.x > 1.0 || PrevUv.y < 0.0 || PrevUv.y > 1.0) {
        return float4(CurrRgb, 1.0);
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
                Neighbor = CurrRgb;
            }
            float3 Ycc = RgbToYCoCg(Neighbor);
            float W = 1.0 / (1.0 + max(Ycc.x, 0.0));
            M1 += Ycc * W;
            M2 += (Ycc * Ycc) * W;
            WeightSum += W;
        }
    }

    float InvWeight = 1.0 / max(WeightSum, 1e-5);
    float3 Mean = M1 * InvWeight;
    float3 StdDev = sqrt(max(M2 * InvWeight - Mean * Mean, float3(0.0, 0.0, 0.0)));
    float3 BoxMin = Mean - StdDev * 1.25;
    float3 BoxMax = Mean + StdDev * 1.25;

    float3 HistoryRgb = max(BindlessTextures[NonUniformResourceIndex(Push.PreviousHistoryBindless)]
                                .SampleLevel(PrevUv, 0.0)
                                .rgb,
                            float3(0.0, 0.0, 0.0));
    if (any(isnan(HistoryRgb)) || any(isinf(HistoryRgb))) {
        return float4(CurrRgb, 1.0);
    }
    float3 ClampedHistory = YCoCgToRgb(clamp(RgbToYCoCg(HistoryRgb), BoxMin, BoxMax));

    float WCurr = 1.0 / (1.0 + max(dot(CurrRgb, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float WHist = 1.0 / (1.0 + max(dot(ClampedHistory, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float MotionLen = length(Velocity / max(Push.InverseResolution, float2(1e-5, 1e-5)));
    float Alpha = clamp(Push.BlendFactor + saturate(MotionLen * 0.05) * 0.25, 0.05, 0.5);
    float Blend = (Alpha * WCurr) / max((1.0 - Alpha) * WHist + Alpha * WCurr, 1e-5);
    float3 Resolved = lerp(ClampedHistory, CurrRgb, Blend);
    return float4(Resolved, 1.0);
}
