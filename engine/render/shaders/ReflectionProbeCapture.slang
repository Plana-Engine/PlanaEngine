import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

[[vk::push_constant]] ConstantBuffer<ReflectionProbeCapturePushConstants> Push;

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

float3 CubeFaceUvToDirectionUnnormalized(uint FaceIndex, float2 Uv) {
    float U = Uv.x * 2.0 - 1.0;
    float V = Uv.y * 2.0 - 1.0;
    if (FaceIndex == 0u) {
        return float3(1.0, -V, -U);
    }
    if (FaceIndex == 1u) {
        return float3(-1.0, -V, U);
    }
    if (FaceIndex == 2u) {
        return float3(U, 1.0, V);
    }
    if (FaceIndex == 3u) {
        return float3(U, -1.0, -V);
    }
    if (FaceIndex == 4u) {
        return float3(U, -V, 1.0);
    }
    return float3(-U, -V, -1.0);
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    if (Push.Step == ReflectionProbeCaptureStep::CopyFace) {
        float3 Direction = normalize(CubeFaceUvToDirectionUnnormalized(Push.FaceIndex, Input.Uv));
        float4 Clip = mul(Push.FaceViewProj, float4(Direction, 1.0));
        float2 Ndc = Clip.xy / max(Clip.w, 1e-6);
        float2 SourceUv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
        float3 Color =
            BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(saturate(SourceUv), 0.0).rgb;
        return float4(max(Color, float3(0.0, 0.0, 0.0)), 1.0);
    }

    float TexelUv = 1.0 / float(max(Push.TargetDimension, 1u));
    float3 Sum = float3(0.0, 0.0, 0.0);
    uint Width;
    uint Height;
    BindlessCubemaps[NonUniformResourceIndex(Push.SourceBindless)].GetDimensions(Width, Height);
    // One tap covers two by two texels of the source.
    uint TapsPerAxis = max(Width / (2u * max(Push.TargetDimension, 1u)), 4u);
    for (uint Y = 0u; Y < TapsPerAxis; ++Y) {
        for (uint X = 0u; X < TapsPerAxis; ++X) {
            float2 Offset = ((float2(float(X), float(Y)) + 0.5) / float(TapsPerAxis) - 0.5) * TexelUv;
            float3 Direction = normalize(CubeFaceUvToDirectionUnnormalized(Push.FaceIndex, Input.Uv + Offset));
            Sum += BindlessCubemaps[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Direction, 0.0).rgb;
        }
    }
    return float4(Sum / float(TapsPerAxis * TapsPerAxis), 1.0);
}
