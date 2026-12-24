// Intel XeGTAO (MIT), https://github.com/GameTechDev/XeGTAO
// Bend Studio screen space shadows (Apache-2.0), https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/

import PbrCommon;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];

[[vk::push_constant]] ConstantBuffer<ScreenOcclusionPushConstants> Push;

#include "ScreenSpace.slang"
#include "PreviousFrame.slang"

static const float AveragedFrames = 16.0;

static const uint Bayer4x4[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };

float2 SpatialNoise(uint2 Pixel) {
    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]) + float(Push.NoiseFrame % 64u) * 16.0;
    return frac(float2(0.5, 0.5) + Index * float2(0.7548776662, 0.5698402910));
}

float FastAcos(float X) {
    float Result = -0.156583 * abs(X) + Pi * 0.5;
    Result *= sqrt(1.0 - abs(X));
    return (X >= 0.0) ? Result : Pi - Result;
}

float ComputeGtao(float2 Uv, float3 P, float3 N, float2 Noise) {
    float3 V = TowardEye(P);
    float PixelSizeAtDepth = HalfExtentAt(P.z).y * 2.0 * Push.InverseResolution.y;
    float ScreenRadiusPx = Push.AoRadiusM / max(PixelSizeAtDepth, 1e-6);
    if (ScreenRadiusPx < 1.3) {
        return 1.0;
    }
    float FalloffRange = Push.AoFalloffRange * Push.AoRadiusM;
    float FalloffFrom = Push.AoRadiusM * (1.0 - Push.AoFalloffRange);
    float FalloffMultiplier = -1.0 / max(FalloffRange, 1e-4);
    float FalloffAdd = FalloffFrom / max(FalloffRange, 1e-4) + 1.0;
    float MinS = 1.3 / ScreenRadiusPx;

    uint SliceCount = Push.AoSliceCount;
    uint StepCount = max(Push.AoStepsPerSlice, 1u);
    float Visibility = 0.0;
    for (uint Slice = 0u; Slice < SliceCount; ++Slice) {
        float Phi = (float(Slice) + Noise.x) * (Pi / float(SliceCount));
        float3 Direction = float3(cos(Phi), sin(Phi), 0.0);
        float2 Omega = float2(Direction.x, -Direction.y) * ScreenRadiusPx;

        float3 OrthogonalDirection = Direction - dot(Direction, V) * V;
        float3 Axis = normalize(cross(OrthogonalDirection, V));
        float3 ProjN = N - Axis * dot(N, Axis);
        float ProjNLength = length(ProjN);
        float SignN = (dot(OrthogonalDirection, ProjN) >= 0.0) ? 1.0 : -1.0;
        float CosN = saturate(dot(ProjN, V) / max(ProjNLength, 1e-6));
        float NAngle = SignN * FastAcos(CosN);

        float LowCos0 = cos(NAngle + Pi * 0.5);
        float LowCos1 = cos(NAngle - Pi * 0.5);
        float HorizonCos0 = LowCos0;
        float HorizonCos1 = LowCos1;

        for (uint Step = 0u; Step < StepCount; ++Step) {
            float S = (float(Step) + Noise.y) / float(StepCount);
            S = S * S + MinS;
            float2 OffsetPx = round(Omega * S);
            float2 OffsetUv = OffsetPx * Push.InverseResolution;

            float3 Delta0 = LoadViewPosition(Uv + OffsetUv) - P;
            float3 Delta1 = LoadViewPosition(Uv - OffsetUv) - P;
            float Distance0 = length(Delta0);
            float Distance1 = length(Delta1);
            float Cos0 = dot(Delta0 / max(Distance0, 1e-6), V);
            float Cos1 = dot(Delta1 / max(Distance1, 1e-6), V);
            float Weight0 = saturate(Distance0 * FalloffMultiplier + FalloffAdd);
            float Weight1 = saturate(Distance1 * FalloffMultiplier + FalloffAdd);
            HorizonCos0 = max(HorizonCos0, lerp(LowCos0, Cos0, Weight0));
            HorizonCos1 = max(HorizonCos1, lerp(LowCos1, Cos1, Weight1));
        }

        ProjNLength = lerp(ProjNLength, 1.0, 0.05);
        float H0 = -FastAcos(HorizonCos1);
        float H1 = FastAcos(HorizonCos0);
        H0 = NAngle + clamp(H0 - NAngle, -Pi * 0.5, Pi * 0.5);
        H1 = NAngle + clamp(H1 - NAngle, -Pi * 0.5, Pi * 0.5);
        float SinN = sin(NAngle);
        float Arc0 = (CosN + 2.0 * H0 * SinN - cos(2.0 * H0 - NAngle)) * 0.25;
        float Arc1 = (CosN + 2.0 * H1 * SinN - cos(2.0 * H1 - NAngle)) * 0.25;
        Visibility += ProjNLength * (Arc0 + Arc1);
    }
    Visibility /= float(SliceCount);
    return max(pow(saturate(Visibility), Push.AoPower), 0.03);
}

float ComputeContactShadow(float3 P, float3 N, float Noise) {
    float3 L = Push.SunDirectionView;
    float NdotL = dot(N, L);
    if (NdotL <= 0.0) {
        return 1.0;
    }
    float3 RayEnd = P + L * Push.ContactLengthM;
    if (RayEnd.z <= Push.NearPlane) {
        float T = (P.z - Push.NearPlane * 1.01) / max(P.z - RayEnd.z, 1e-6);
        RayEnd = P + (RayEnd - P) * saturate(T);
    }
    float2 StartUv = UvFromViewPosition(P);
    float2 EndUv = UvFromViewPosition(RayEnd);
    float RayPixels = length((EndUv - StartUv) / Push.InverseResolution);
    if (RayPixels < 1.0) {
        return 1.0;
    }

    float Occlusion = 0.0;
    for (uint Step = 0u; Step < Push.ContactStepCount; ++Step) {
        float T = (float(Step) + Noise) / float(Push.ContactStepCount);
        if (T * RayPixels < 1.0) {
            continue;
        }
        float3 Q = lerp(P, RayEnd, T);
        float2 QUv = UvFromViewPosition(Q);
        if (any(QUv < float2(0.0, 0.0)) || any(QUv > float2(1.0, 1.0))) {
            break;
        }
        float SceneZ = ViewDepthFromDevice(SampleDeviceDepth(QUv));
        float Delta = Q.z - SceneZ;
        float Bias = Q.z * 0.002 + 0.002;
        float Thickness = Push.ContactThicknessM + Q.z * Push.ContactThicknessPerM;
        if (Delta > Bias && Delta < Thickness) {
            Occlusion = max(Occlusion, 1.0 - smoothstep(0.75, 1.0, T));
        }
    }
    return 1.0 - Occlusion * smoothstep(0.0, 0.15, NdotL);
}

// Half of the pixels are computed each frame, in a checkerboard that swaps every frame, packed into the left half of
// the target. The denoise reads the computed half of each pixel's neighbours.
bool IsComputed(int2 Pixel) {
    const float2 Uv = (float2(Pixel) + 0.5) * Push.InverseResolution;
    return all(Uv > float2(0.0, 0.0)) && all(Uv < float2(1.0, 1.0)) &&
           ((uint(Pixel.x) + uint(Pixel.y) + Push.NoiseFrame) & 1u) == 0u;
}

[shader("fragment")]
float4 OcclusionMain(FullscreenOutput Input) : SV_Target0 {
    uint2 Pixel = uint2(Input.Position.xy);
    Pixel.x = Pixel.x * 2u + ((Pixel.y + Push.NoiseFrame) & 1u);
    float2 Uv = (float2(Pixel) + 0.5) * Push.InverseResolution;
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(1.0, 1.0, 0.0, 0.0);
    }
    float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ReconstructViewNormal(Uv, P, Push.InverseResolution);
    float2 Noise = SpatialNoise(Pixel);

    float Ao = (Push.AoSliceCount > 0u) ? ComputeGtao(Uv, P, N, Noise) : 1.0;
    float Contact = (Push.ContactLengthM > 0.0) ? ComputeContactShadow(P, N, Noise.x) : 1.0;
    return float4(Ao, Contact, 0.0, 0.0);
}

// The occlusion the last frames found on this surface and how many they were, or 0 frames if it was not seen.
float2 LoadHistory(float2 Uv, float ViewZ) {
    const float2 Texel = Uv / Push.InverseResolution - 0.5;
    const int2 First = int2(floor(Texel));
    const float2 Share = Texel - float2(First);
    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    for (int Corner = 0; Corner < 4; ++Corner) {
        const int2 Step = int2(Corner & 1, Corner >> 1);
        const float4 Tap =
            BindlessTextures[NonUniformResourceIndex(Push.HistoryBindless)].Load(int3(First + Step, 0));
        const float2 Near = lerp(1.0 - Share, Share, float2(Step));
        const float Weight = abs(Tap.b - ViewZ) <= max(ViewZ * 0.02, 0.05) ? Near.x * Near.y : 0.0;
        Sum += Tap.ra * Weight;
        WeightSum += Weight;
    }
    return WeightSum > 0.05 ? Sum / WeightSum : float2(0.0, 0.0);
}

[shader("fragment")]
float4 DenoiseMain(FullscreenOutput Input) : SV_Target0 {
    int2 Pixel = int2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.InverseResolution;
    float CenterZ = ViewDepthFromDevice(SampleDeviceDepth(Uv));
    float DepthTolerance = max(CenterZ * 0.03, 0.01);

    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    float Low = 1.0;
    float High = 0.0;
    for (int Dy = -2; Dy <= 1; ++Dy) {
        for (int Dx = -2; Dx <= 1; ++Dx) {
            const int2 Tap = Pixel + int2(Dx, Dy);
            if (!IsComputed(Tap)) {
                continue;
            }
            float2 TapUv = (float2(Tap) + 0.5) * Push.InverseResolution;
            float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
            float Weight = saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) + 1e-3;
            const int3 Packed = int3(Tap.x / 2, Tap.y, 0);
            const float2 Traced = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].Load(Packed).rg;
            Low = min(Low, Traced.r);
            High = max(High, Traced.r);
            Sum += Traced * Weight;
            WeightSum += Weight;
        }
    }
    float2 Filtered = Sum / WeightSum;
    float Frames = 1.0;
    // TAA holds its history to the colours around the pixel, so it cannot average noise that is even over a few pixels.
    if (Push.HistoryBindless != 0xFFFFFFFFu && Push.AoSliceCount > 0u && SampleDeviceDepth(Uv) < 1.0) {
        const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
        float2 PreviousUv;
        if (FindPreviousUv(Globals, ViewPositionFromUv(Uv, CenterZ), PreviousUv)) {
            // Both ends of the motion leave the jitter out, so a still camera reads the same texel and nothing blurs.
            const float2 HistoryUv = PreviousUv + float2(Push.JitterNdc.x, -Push.JitterNdc.y) * 0.5;
            const float2 History = LoadHistory(HistoryUv, CenterZ);
            Frames = min(History.g + 1.0, AveragedFrames);
            Filtered.r = lerp(clamp(History.r, Low, High), Filtered.r, 1.0 / Frames);
        }
    }
    return float4(Filtered, CenterZ, Frames);
}
