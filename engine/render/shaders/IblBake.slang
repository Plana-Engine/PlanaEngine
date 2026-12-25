import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

[[vk::push_constant]] ConstantBuffer<IblBakePushConstants> Push;

#include "SkyAtmosphere.slang"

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

float3 CubeFaceUvToDirection(uint FaceIndex, float2 Uv) {
    float U = Uv.x * 2.0 - 1.0;
    float V = Uv.y * 2.0 - 1.0;
    if (FaceIndex == 0u) {
        return normalize(float3(1.0, -V, -U));
    }
    if (FaceIndex == 1u) {
        return normalize(float3(-1.0, -V, U));
    }
    if (FaceIndex == 2u) {
        return normalize(float3(U, 1.0, V));
    }
    if (FaceIndex == 3u) {
        return normalize(float3(U, -1.0, -V));
    }
    if (FaceIndex == 4u) {
        return normalize(float3(U, -V, 1.0));
    }
    return normalize(float3(-U, -V, -1.0));
}

float3 SamplePanorama(float3 Direction) {
    uint Width;
    uint Height;
    BindlessTextures[NonUniformResourceIndex(Push.SkyTextureBindless)].GetDimensions(Width, Height);
    float2 Uv = float2((atan2(Direction.x, -Direction.z) + Push.SkyYawRadians) / (2.0 * Pi) + 0.5,
                       acos(clamp(Direction.y, -1.0, 1.0)) / Pi);
    float Lod = max(log2(float(Width) / float(4u * Push.PanoramaCubeDimension)), 0.0);
    return BindlessTextures[NonUniformResourceIndex(Push.SkyTextureBindless)].SampleLevel(Uv, Lod).rgb;
}

float FilteredSampleLod(float Pdf, uint Samples) {
    float SampleSolidAngle = 1.0 / max(float(Samples) * Pdf, 1e-6);
    float TexelSolidAngle = 4.0 * Pi / (6.0 * float(Push.PanoramaCubeDimension) * float(Push.PanoramaCubeDimension));
    return max(0.5 * log2(SampleSolidAngle / TexelSolidAngle) + 1.0, 0.0);
}

float RadicalInverseVdC(uint Bits) {
    Bits = (Bits << 16u) | (Bits >> 16u);
    Bits = ((Bits & 0x55555555u) << 1u) | ((Bits & 0xAAAAAAAAu) >> 1u);
    Bits = ((Bits & 0x33333333u) << 2u) | ((Bits & 0xCCCCCCCCu) >> 2u);
    Bits = ((Bits & 0x0F0F0F0Fu) << 4u) | ((Bits & 0xF0F0F0F0u) >> 4u);
    Bits = ((Bits & 0x00FF00FFu) << 8u) | ((Bits & 0xFF00FF00u) >> 8u);
    return float(Bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint Index, uint Count) {
    return float2(float(Index) / float(max(Count, 1u)), RadicalInverseVdC(Index));
}

float3 ImportanceSampleGgx(float2 Xi, float3 N, float Roughness) {
    float A = Roughness * Roughness;
    float Phi = 2.0 * Pi * Xi.x;
    float CosTheta = sqrt((1.0 - Xi.y) / max(1.0 + (A * A - 1.0) * Xi.y, 1e-6));
    float SinTheta = sqrt(max(1.0 - CosTheta * CosTheta, 0.0));

    float3 HLocal = float3(cos(Phi) * SinTheta, sin(Phi) * SinTheta, CosTheta);
    float3 Up = (abs(N.z) < 0.999) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 Tangent = normalize(cross(Up, N));
    float3 Bitangent = cross(N, Tangent);
    return normalize(Tangent * HLocal.x + Bitangent * HLocal.y + N * HLocal.z);
}

// Sums the light over every texel of a coarse mip. A few random directions would catch the sun for one texel and miss
// it for the next, which shows as blotches on smooth matte surfaces.
float3 IntegrateIrradiance(float3 N) {
    const uint Dimension = 8u;
    uint Width;
    uint Height;
    BindlessCubemaps[NonUniformResourceIndex(Push.SourceCubeBindless)].GetDimensions(Width, Height);
    float Lod = log2(float(Width) / float(Dimension));
    float3 Accumulated = float3(0.0, 0.0, 0.0);
    float TotalWeight = 0.0;
    for (uint Texel = 0u; Texel < 6u * Dimension * Dimension; ++Texel) {
        uint2 Position = uint2(Texel % Dimension, (Texel / Dimension) % Dimension);
        float2 Uv = (float2(Position) + 0.5) / float(Dimension);
        float3 L = CubeFaceUvToDirection(Texel / (Dimension * Dimension), Uv);
        float2 OnFace = Uv * 2.0 - 1.0;
        float SolidAngle = pow(1.0 + dot(OnFace, OnFace), -1.5);
        float Weight = SolidAngle * max(dot(N, L), 0.0);
        if (Weight > 0.0) {
            float3 Radiance =
                BindlessCubemaps[NonUniformResourceIndex(Push.SourceCubeBindless)].SampleLevel(L, Lod).rgb;
            Accumulated += min(Radiance, LargestSkyRadiance(Push.SkyTableBindless, 16.0)) * Weight;
            TotalWeight += Weight;
        }
    }
    return Accumulated / TotalWeight;
}

float2 IntegrateBrdf(float NdotV, float Roughness, uint NumSamples) {
    NdotV = clamp(NdotV, 0.001, 1.0);
    float3 V = float3(sqrt(1.0 - NdotV * NdotV), 0.0, NdotV);
    float3 N = float3(0.0, 0.0, 1.0);

    float Scale = 0.0;
    float Bias = 0.0;

    for (uint Index = 0u; Index < NumSamples; ++Index) {
        float2 Xi = Hammersley(Index, NumSamples);
        float3 H = ImportanceSampleGgx(Xi, N, max(Roughness, 0.02));
        float3 L = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = saturate(L.z);
        float NdotH = saturate(H.z);
        float VdotH = saturate(dot(V, H));

        if (NdotL > 0.0) {
            float Visibility = VisibilitySmithGgxCorrelated(NdotV, NdotL, Roughness);
            float GVisibility = 4.0 * Visibility * NdotL * VdotH / max(NdotH, 1e-5);
            float Fc = pow(1.0 - VdotH, 5.0);
            Scale += (1.0 - Fc) * GVisibility;
            Bias += Fc * GVisibility;
        }
    }

    return float2(Scale, Bias) / float(max(NumSamples, 1u));
}

[shader("fragment")]
float4 FragmentMain(FullscreenOutput Input) : SV_Target0 {
    uint Samples = max(Push.SampleCount, 16u);

    if (Push.Mode == 3u) {
        float2 Brdf = IntegrateBrdf(Input.Uv.x, Input.Uv.y, Samples);
        return float4(Brdf.x, Brdf.y, 0.0, 1.0);
    }

    float3 Direction = CubeFaceUvToDirection(Push.FaceIndex, Input.Uv);

    if (Push.Mode == 0u) {
        if (Push.SkyTextureBindless != 0xFFFFFFFFu) {
            return float4(SamplePanorama(Direction), 1.0);
        }
        // The texels of the coarse mips are wider than the glow around the sun.
        const uint TapsPerAxis = 4u;
        float3 Sky = float3(0.0, 0.0, 0.0);
        for (uint Tap = 0u; Tap < TapsPerAxis * TapsPerAxis; ++Tap) {
            float2 Offset = (float2(Tap % TapsPerAxis, Tap / TapsPerAxis) + 0.5) / float(TapsPerAxis) - 0.5;
            float2 TapUv = Input.Uv + Offset / float(Push.PanoramaCubeDimension);
            const float3 TapDirection = CubeFaceUvToDirection(Push.FaceIndex, TapUv);
            if (Push.SkyTableBindless != 0xFFFFFFFFu) {
                Sky += SampleSkyTable(Push.SkyTableBindless, Push.CameraRadiusKm, TapDirection,
                                      Push.SunDirectionAndRoughness.xyz);
                continue;
            }
            Sky += EvaluateAnalyticalSky(TapDirection,
                                         Push.SunDirectionAndRoughness.xyz, Push.SunLit != 0u, Push.ZenithColor.rgb,
                                         Push.HorizonColor.rgb, Push.GroundColor.rgb);
        }
        return float4(Sky / float(TapsPerAxis * TapsPerAxis), 1.0);
    }

    if (Push.Mode == 1u) {
        return float4(IntegrateIrradiance(Direction), 1.0);
    }

    float Roughness = clamp(Push.SunDirectionAndRoughness.w, 0.0, 1.0);
    float3 N = Direction;
    float3 V = N;
    float3 Prefiltered = float3(0.0, 0.0, 0.0);
    float TotalWeight = 0.0;

    for (uint Index = 0u; Index < Samples; ++Index) {
        float2 Xi = Hammersley(Index, Samples);
        float3 H = ImportanceSampleGgx(Xi, N, max(Roughness, 0.01));
        float3 L = normalize(2.0 * dot(V, H) * H - V);
        float NdotL = max(dot(N, L), 0.0);
        if (NdotL > 0.0) {
            float Lod = Roughness * 2.0;
            if (Push.PanoramaCubeDimension > 0u) {
                Lod = Roughness > 0.0 ? FilteredSampleLod(DistributionGgx(dot(N, H), Roughness) * 0.25, Samples) : 0.0;
            }
            float3 SampleCol = BindlessCubemaps[NonUniformResourceIndex(Push.SourceCubeBindless)]
                                   .SampleLevel(L, Lod)
                                   .rgb;
            Prefiltered += min(SampleCol, LargestSkyRadiance(Push.SkyTableBindless, 24.0)) * NdotL;
            TotalWeight += NdotL;
        }
    }

    Prefiltered /= max(TotalWeight, 1e-5);
    return float4(Prefiltered, 1.0);
}
