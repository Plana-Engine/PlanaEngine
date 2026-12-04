// Reflection probe capture helpers (fullscreen passes writing one cube face of one mip each):
// Mode 0: copies a rendered face view (2D, the renderer's usual flipped-Y screen layout) into the capture cube face,
//         by projecting each cube texel's direction through that face view's rotation-only view-projection.
// Mode 1: fills a mip of the source cube from the capture cube's mip 0 with a 4x4 box of taps over the texel's
//         footprint, so the GGX prefilter and irradiance passes can read blurred mips.

import PbrCommon;

struct ReflectionProbeCapturePushConstants {
    float4x4 FaceViewProj;
    uint Mode;
    uint FaceIndex;
    uint SourceBindless;
    uint TargetDimension;
};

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

// Cube face texel -> direction (Vulkan cube map convention, same as IblBake.slang).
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
    if (Push.Mode == 0u) {
        float3 Direction = normalize(CubeFaceUvToDirectionUnnormalized(Push.FaceIndex, Input.Uv));
        float4 Clip = mul(Push.FaceViewProj, float4(Direction, 1.0));
        float2 Ndc = Clip.xy / max(Clip.w, 1e-6);
        float2 SourceUv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
        float3 Color =
            BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(saturate(SourceUv), 0.0).rgb;
        return float4(max(Color, float3(0.0, 0.0, 0.0)), 1.0);
    }

    // Mode 1: box-filtered mip from the full-resolution capture.
    float TexelUv = 1.0 / float(max(Push.TargetDimension, 1u));
    float3 Sum = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int Y = 0; Y < 4; ++Y) {
        [unroll]
        for (int X = 0; X < 4; ++X) {
            float2 Offset = (float2(float(X), float(Y)) - 1.5) * 0.25 * TexelUv;
            float3 Direction = normalize(CubeFaceUvToDirectionUnnormalized(Push.FaceIndex, Input.Uv + Offset));
            Sum += BindlessCubemaps[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Direction, 0.0).rgb;
        }
    }
    return float4(Sum / 16.0, 1.0);
}
