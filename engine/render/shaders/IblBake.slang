import PbrCommon;

struct IblBakePushConstants {
    float4 SunDirectionAndRoughness; // xyz = SunDirection, w = Roughness
    float4 ZenithColor;
    float4 HorizonColor;
    float4 GroundColor;
    uint Mode; // 0 = SkyCube, 1 = Irradiance, 2 = PrefilterSpecular, 3 = BrdfLut
    uint FaceIndex;
    uint SourceCubeBindless;
    uint SampleCount;
    uint SkyTextureBindless;    // Mode 0: equirectangular HDR panorama, 0xFFFFFFFF = the gradient sky
    float SkyYawRadians;
    uint PanoramaCubeDimension; // Mode 0: width of the mip written; modes 1 and 2: width of the source cube's mip 0
                                // when it holds a panorama, 0 = a smooth source sampled at fixed mips
    uint Reserved0;
};

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];

[[vk::push_constant]] ConstantBuffer<IblBakePushConstants> Push;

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

// The panorama's center is toward -Z at yaw 0 and its right half toward +X. The mip whose texels match the written
// cube texels keeps small bright lights from aliasing.
float3 SamplePanorama(float3 Direction) {
    uint Width;
    uint Height;
    BindlessTextures[NonUniformResourceIndex(Push.SkyTextureBindless)].GetDimensions(Width, Height);
    float2 Uv = float2((atan2(Direction.x, -Direction.z) + Push.SkyYawRadians) / (2.0 * Pi) + 0.5,
                       acos(clamp(Direction.y, -1.0, 1.0)) / Pi);
    float Lod = max(log2(float(Width) / float(4u * Push.PanoramaCubeDimension)), 0.0);
    return BindlessTextures[NonUniformResourceIndex(Push.SkyTextureBindless)].SampleLevel(Uv, Lod).rgb;
}

// Filtered importance sampling (Krivanek and Colbert 2008): the source mip whose texels cover the solid angle one
// sample stands for, so a panorama's small bright lights do not turn into speckles.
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

float3 ImportanceSampleCosineHemisphere(float2 Xi, float3 N) {
    float Phi = 2.0 * Pi * Xi.x;
    float CosTheta = sqrt(max(1.0 - Xi.y, 0.0));
    float SinTheta = sqrt(Xi.y);

    float3 LocalDirection = float3(cos(Phi) * SinTheta, sin(Phi) * SinTheta, CosTheta);
    float3 Up = (abs(N.z) < 0.999) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 Tangent = normalize(cross(Up, N));
    float3 Bitangent = cross(N, Tangent);
    return normalize(Tangent * LocalDirection.x + Bitangent * LocalDirection.y + N * LocalDirection.z);
}

float GeometrySchlickIbl(float NdotV, float Roughness) {
    float K = (Roughness * Roughness) * 0.5;
    return NdotV / max(NdotV * (1.0 - K) + K, 1e-5);
}

float GeometrySmithIbl(float3 N, float3 V, float3 L, float Roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickIbl(NdotV, Roughness) * GeometrySchlickIbl(NdotL, Roughness);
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
            float G = GeometrySmithIbl(N, V, L, Roughness);
            float GVisibility = (G * VdotH) / max(NdotH * NdotV, 1e-5);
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
        float3 Sky = EvaluateAnalyticalSky(Direction, Push.SunDirectionAndRoughness.xyz, Push.ZenithColor.rgb,
                                           Push.HorizonColor.rgb, Push.GroundColor.rgb);
        return float4(Sky, 1.0);
    }

    if (Push.Mode == 1u) {
        float3 Accumulated = float3(0.0, 0.0, 0.0);
        for (uint Index = 0u; Index < Samples; ++Index) {
            float2 Xi = Hammersley(Index, Samples);
            float3 L = ImportanceSampleCosineHemisphere(Xi, Direction);
            float Lod = 1.0;
            if (Push.PanoramaCubeDimension > 0u) {
                Lod = FilteredSampleLod(max(dot(Direction, L), 0.0) / Pi, Samples);
            }
            float3 Radiance = BindlessCubemaps[NonUniformResourceIndex(Push.SourceCubeBindless)]
                                  .SampleLevel(L, Lod)
                                  .rgb;
            Accumulated += min(Radiance, float3(16.0, 16.0, 16.0));
        }
        return float4(Accumulated / float(Samples), 1.0);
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
                // With V = N the half vector's density D * NdotH / (4 * VdotH) is D / 4.
                Lod = Roughness > 0.0 ? FilteredSampleLod(DistributionGgx(dot(N, H), Roughness) * 0.25, Samples) : 0.0;
            }
            float3 SampleCol = BindlessCubemaps[NonUniformResourceIndex(Push.SourceCubeBindless)]
                                   .SampleLevel(L, Lod)
                                   .rgb;
            Prefiltered += min(SampleCol, float3(24.0, 24.0, 24.0)) * NdotL;
            TotalWeight += NdotL;
        }
    }

    Prefiltered /= max(TotalWeight, 1e-5);
    return float4(Prefiltered, 1.0);
}
