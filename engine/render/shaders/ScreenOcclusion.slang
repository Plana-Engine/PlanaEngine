// Intel XeGTAO (MIT), https://github.com/GameTechDev/XeGTAO
// Bend Studio screen space shadows (Apache-2.0), https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/

import Fullscreen;
import PbrCommon;

struct ScreenOcclusionBindings {
    SamplerState NearestClamp;
    Texture2D Source;
    Texture2D Depth;
};
[[vk::binding(0, 3)]] ParameterBlock<ScreenOcclusionBindings> Pass;

[[vk::push_constant]] ConstantBuffer<ScreenOcclusionPushConstants> Push;

#include "ScreenSpace.slang"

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
    float PixelSizeAtDepth = HalfExtentAt(P.z).y * 2.0 * Push.Screen.InverseResolution.y;
    float ScreenRadiusPx = Push.AoRadiusM / max(PixelSizeAtDepth, 1e-6);
    if (ScreenRadiusPx < 1.3) {
        return 1.0;
    }
    float FalloffRange = Push.AoFalloffRange * Push.AoRadiusM;
    float FalloffFrom = Push.AoRadiusM * (1.0 - Push.AoFalloffRange);
    float FalloffMultiplier = -1.0 / max(FalloffRange, 1e-4);
    float FalloffAdd = FalloffFrom / max(FalloffRange, 1e-4) + 1.0;
    float MinS = 1.3 / ScreenRadiusPx;

    uint SliceCount = max(Push.AoSliceCount, 1u);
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
            float2 OffsetUv = OffsetPx * Push.Screen.InverseResolution;

            float3 Delta0 = LoadScreenView(Uv + OffsetUv) - P;
            float3 Delta1 = LoadScreenView(Uv - OffsetUv) - P;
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
    float3 L = Push.SunDirectionView.xyz;
    float NdotL = dot(N, L);
    if (NdotL <= 0.0) {
        return 1.0;
    }
    float3 RayEnd = P + L * Push.ContactLengthM;
    if (RayEnd.z <= Push.Screen.NearPlane) {
        float T = (P.z - Push.Screen.NearPlane * 1.01) / max(P.z - RayEnd.z, 1e-6);
        RayEnd = P + (RayEnd - P) * saturate(T);
    }
    float2 StartUv = UvFromScreenView(P);
    float2 EndUv = UvFromScreenView(RayEnd);
    float RayPixels = length((EndUv - StartUv) / Push.Screen.InverseResolution);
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
        float2 QUv = UvFromScreenView(Q);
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

// One pixel of each two by two is computed in a frame, another one in the next, packed into a target of half the size.
// The denoise reads the computed ones around each pixel, and the anti-aliasing adds up the frames.
uint2 ComputedPixelOfBlock() {
    const uint2 Order[4] = { uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u) };
    return Order[Push.NoiseFrame & 3u];
}

[shader("fragment")]
float4 OcclusionMain(FullscreenOutput Input) : SV_Target0 {
    const uint2 Pixel = uint2(Input.Position.xy) * 2u + ComputedPixelOfBlock();
    float2 Uv = (float2(Pixel) + 0.5) * Push.Screen.InverseResolution;
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(1.0, 1.0, 0.0, 0.0);
    }
    float3 P = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ReconstructScreenViewNormal(Uv, P, Push.Screen.InverseResolution);
    float2 Noise = SpatialNoise(Pixel);

    float Ao = ((Push.Flags & ScreenOcclusionFlagAo) != 0u) ? ComputeGtao(Uv, P, N, Noise) : 1.0;
    float Contact = ((Push.Flags & ScreenOcclusionFlagContact) != 0u) ? ComputeContactShadow(P, N, Noise.x) : 1.0;
    return float4(Ao, Contact, 0.0, 0.0);
}

[shader("fragment")]
float4 DenoiseMain(FullscreenOutput Input) : SV_Target0 {
    int2 Pixel = int2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.Screen.InverseResolution;
    float CenterZ = ViewDepthFromDevice(SampleDeviceDepth(Uv));
    float DepthTolerance = max(CenterZ * 0.03, 0.01);

    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    const int2 Offset = int2(ComputedPixelOfBlock());
    const int2 LastBlock = (int2(1.0 / Push.Screen.InverseResolution + 0.5) - 1) / 2;
    // The computed pixels of the four by four around this one.
    const int2 FirstBlock = (Pixel - 1 - Offset) >> 1;
    for (int Item = 0; Item < 4; ++Item) {
        const int2 Block = clamp(FirstBlock + int2(Item & 1, Item >> 1), int2(0, 0), LastBlock);
        const float2 TapUv = (float2(Block * 2 + Offset) + 0.5) * Push.Screen.InverseResolution;
        const float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
        const float Weight = saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) + 1e-3;
        Sum += Pass.Source.Load(int3(Block, 0)).rg * Weight;
        WeightSum += Weight;
    }
    return float4(Sum / WeightSum, 0.0, 0.0);
}
