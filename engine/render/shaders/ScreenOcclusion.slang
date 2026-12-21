// Screen-space occlusion from the depth prepass, written to one RG16F target that the forward pass samples at
// each pixel's own position:
//   r = ambient occlusion visibility (GTAO, Jimenez et al. 2016 "Practical Realtime Strategies for Accurate
//       Indirect Occlusion"; the horizon search, falloff and integration follow Intel's XeGTAO, MIT license,
//       https://github.com/GameTechDev/XeGTAO). Normals are reconstructed from depth, so no normal buffer is needed.
//   g = sun contact shadow visibility (short screen-space ray toward the sun; pixel-uniform stepping and the
//       thickness test follow Bend Studio's "Bend Screen Space Shadows" (Days Gone), Apache-2.0,
//       https://www.bendstudio.com/blog/inside-bend-screen-space-shadows/; its wavefront dispatch is not used).
// OcclusionMain writes the noisy raw result (4x4 interleaved sample pattern); DenoiseMain removes the pattern with a
// depth-aware 4x4 blur.
//
// View space here is XeGTAO's: x right, y up, z = positive distance in front of the camera (the engine's view
// space negated along z).

import PbrCommon;

struct ScreenOcclusionPushConstants {
    uint DepthBindless;   // prepass depth (both passes)
    uint SourceBindless;  // raw occlusion (DenoiseMain)
    uint Flags;           // ScreenOcclusionFlag* bits
    uint NoiseFrame;      // advances the sample pattern each frame (0 without TAA)
    float2 InverseResolution;
    float NearPlane;
    float FarPlane;
    float HalfSlopeX;     // the view shape (render::ViewShape): visible half-size at depth z is
    float HalfSlopeY;     // HalfSlope * z + HalfOffset
    float AoRadiusM;
    float AoFalloffRange; // fraction of AoRadiusM
    float AoPower;
    uint AoSliceCount;
    uint AoStepsPerSlice;
    float ContactLengthM;
    float4 SunDirectionView;    // xyz = unit direction toward the sun in this file's view space
    float2 JitterNdc;     // TAA projection jitter in NDC (subtracted before reconstruction)
    float ContactThicknessM;    // how thick the contact shadow ray assumes every surface to be,
    float ContactThicknessPerM; // plus this much per meter of view depth
    uint ContactStepCount;
    uint Orthographic;    // 1 = orthographic projection
    float HalfOffsetX;
    float HalfOffsetY;
};

static const uint ScreenOcclusionFlagAo = 1u;
static const uint ScreenOcclusionFlagContact = 2u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

[[vk::push_constant]] ConstantBuffer<ScreenOcclusionPushConstants> Push;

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

float SampleDeviceDepth(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.DepthBindless)].SampleLevel(Uv, 0.0).r;
}

float2 HalfExtentAt(float ViewZ) {
    return float2(Push.HalfSlopeX, Push.HalfSlopeY) * ViewZ + float2(Push.HalfOffsetX, Push.HalfOffsetY);
}

// Unit vector from a view-space point toward the eye: the same everywhere for an orthographic view.
float3 TowardEye(float3 P) {
    return (Push.Orthographic != 0u) ? float3(0.0, 0.0, -1.0) : normalize(-P);
}

float ViewDepthFromDevice(float DeviceDepth) {
    return LinearizeViewDepth(DeviceDepth, Push.NearPlane, Push.FarPlane, Push.Orthographic != 0u);
}

float3 ViewPositionFromUv(float2 Uv, float ViewZ) {
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0) - Push.JitterNdc;
    return float3(Ndc * HalfExtentAt(ViewZ), ViewZ);
}

float2 UvFromViewPosition(float3 P) {
    float2 Ndc = P.xy / HalfExtentAt(P.z) + Push.JitterNdc;
    return float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
}

float3 LoadViewPosition(float2 Uv) {
    return ViewPositionFromUv(Uv, ViewDepthFromDevice(SampleDeviceDepth(Uv)));
}

float3 ReconstructViewNormal(float2 Uv, float3 P) {
    float2 Px = float2(Push.InverseResolution.x, 0.0);
    float2 Py = float2(0.0, Push.InverseResolution.y);
    float3 Left = LoadViewPosition(Uv - Px);
    float3 Right = LoadViewPosition(Uv + Px);
    float3 Up = LoadViewPosition(Uv - Py);
    float3 Down = LoadViewPosition(Uv + Py);
    float3 Dx = (abs(Right.z - P.z) < abs(P.z - Left.z)) ? (Right - P) : (P - Left);
    float3 DyDown = (abs(Down.z - P.z) < abs(P.z - Up.z)) ? (Down - P) : (P - Up);
    float3 N = cross(DyDown, Dx);
    float LengthSquared = dot(N, N);
    if (LengthSquared < 1e-20) {
        return TowardEye(P);
    }
    N *= rsqrt(LengthSquared);
    return (dot(N, P) > 0.0) ? -N : N; // face the camera
}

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

    uint SliceCount = max(Push.AoSliceCount, 1u);
    uint StepCount = max(Push.AoStepsPerSlice, 1u);
    float Visibility = 0.0;
    for (uint Slice = 0u; Slice < SliceCount; ++Slice) {
        float Phi = (float(Slice) + Noise.x) * (Pi / float(SliceCount));
        float3 Direction = float3(cos(Phi), sin(Phi), 0.0);
        float2 Omega = float2(Direction.x, -Direction.y) * ScreenRadiusPx; // screen space, y down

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
    float3 L = Push.SunDirectionView.xyz;
    float NdotL = dot(N, L);
    if (NdotL <= 0.0) {
        return 1.0; // facing away: the regular N.L shading already darkens it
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

[shader("fragment")]
float4 OcclusionMain(FullscreenOutput Input) : SV_Target0 {
    uint2 Pixel = uint2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.InverseResolution;
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(1.0, 1.0, 0.0, 0.0); // sky
    }
    float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ReconstructViewNormal(Uv, P);
    float2 Noise = SpatialNoise(Pixel);

    float Ao = ((Push.Flags & ScreenOcclusionFlagAo) != 0u) ? ComputeGtao(Uv, P, N, Noise) : 1.0;
    float Contact = ((Push.Flags & ScreenOcclusionFlagContact) != 0u) ? ComputeContactShadow(P, N, Noise.x) : 1.0;
    return float4(Ao, Contact, 0.0, 0.0);
}

[shader("fragment")]
float4 DenoiseMain(FullscreenOutput Input) : SV_Target0 {
    int2 Pixel = int2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.InverseResolution;
    float CenterZ = ViewDepthFromDevice(SampleDeviceDepth(Uv));
    float DepthTolerance = max(CenterZ * 0.03, 0.01);

    float2 Sum = float2(0.0, 0.0);
    float WeightSum = 0.0;
    for (int Dy = -2; Dy <= 1; ++Dy) {
        for (int Dx = -2; Dx <= 1; ++Dx) {
            float2 TapUv = (float2(Pixel + int2(Dx, Dy)) + 0.5) * Push.InverseResolution;
            float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
            float Weight = saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) + 1e-3;
            Sum += BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(TapUv, 0.0).rg * Weight;
            WeightSum += Weight;
        }
    }
    return float4(Sum / WeightSum, 0.0, 0.0);
}
