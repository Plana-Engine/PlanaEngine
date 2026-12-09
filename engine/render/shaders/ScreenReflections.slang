// Screen-space reflections of Lit PBR surfaces, written to one RGBA16F target that the forward pass samples at each
// pixel's own position: rgb = reflected radiance, a = confidence (0 = keep the reflection probes / sky IBL).
//
// TraceMain walks a ray per pixel through the prepass depth. The direction is a GGX sample of the surface's normal
// and roughness (visible normals, Heitz 2018 "Sampling the GGX Distribution of Visible Normals"), so glossy surfaces
// get blurred reflections once TAA averages the per-frame samples. The march steps evenly in screen space with
// perspective-correct depth and refines a hit by bisection (the linear-march-plus-refine scheme of McGuire and Mara
// 2014 "Efficient GPU Screen-Space Ray Tracing"). A hit takes its color from last frame's TAA output at the hit's
// reprojected position: the forward pass that writes this frame's color has not run yet.
// ResolveMain removes the per-pixel noise with a small depth- and normal-aware blur that widens with roughness.
//
// View space here is ScreenOcclusion.slang's: x right, y up, z = positive distance in front of the camera (the
// engine's view space negated along z).

import PbrCommon;

struct ScreenReflectionPushConstants {
    uint GlobalsBindless;
    uint DepthBindless;           // prepass depth
    uint NormalRoughnessBindless; // prepass rgb = world normal, a = roughness (1 = no reflection)
    uint HistoryBindless;         // last frame's TAA output (TraceMain)
    uint SourceBindless;          // raw trace result (ResolveMain)
    uint StepCount;
    uint NoiseFrame;
    float MaxRoughness;
    float2 DepthInverseResolution;
    float2 OutputInverseResolution;
    float NearPlane;
    float FarPlane;
    float HalfFovSlopeX;
    float HalfFovSlopeY;
    float MaxDistanceM;
    float ThicknessM;
    float2 JitterNdc;
    float4 CameraOriginDelta;     // xyz = this frame's camera origin minus last frame's
};

// Bisection steps after the march finds the first sample behind the depth buffer.
static const uint RefineSteps = 5u;
// Hits closer than this to the screen border (fraction of the screen) fade out: the ray may continue off screen.
static const float ScreenEdgeFade = 0.08;
// The thickness grows with view depth like the depth buffer's precision.
static const float ThicknessPerM = 0.02;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];

[[vk::push_constant]] ConstantBuffer<ScreenReflectionPushConstants> Push;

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

float4 SampleNormalRoughness(float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Push.NormalRoughnessBindless)].SampleLevel(Uv, 0.0);
}

float ViewDepthFromDevice(float DeviceDepth) {
    return LinearizeViewDepth(DeviceDepth, Push.NearPlane, Push.FarPlane);
}

float3 ViewPositionFromUv(float2 Uv, float ViewZ) {
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0) - Push.JitterNdc;
    return float3(Ndc.x * Push.HalfFovSlopeX * ViewZ, Ndc.y * Push.HalfFovSlopeY * ViewZ, ViewZ);
}

float2 UvFromViewPosition(float3 P) {
    float2 Ndc = float2(P.x / (P.z * Push.HalfFovSlopeX), P.y / (P.z * Push.HalfFovSlopeY)) + Push.JitterNdc;
    return float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
}

// World (camera-relative) direction to this file's view space. CameraRelativeView is a pure rotation.
float3 ViewFromWorldDirection(GpuSceneGlobals Globals, float3 Direction) {
    float3 EngineView = mul(Globals.CameraRelativeView, float4(Direction, 0.0)).xyz;
    return float3(EngineView.x, EngineView.y, -EngineView.z);
}

float3 CameraRelativeFromViewPosition(GpuSceneGlobals Globals, float3 P) {
    // Inverse of a rotation = its transpose: the row-vector product applies the transpose.
    return mul(float4(P.x, P.y, -P.z, 0.0), Globals.CameraRelativeView).xyz;
}

// Two values in [0, 1) per pixel and frame: the R2 sequence over a 4x4 Bayer index, shifted each frame so TAA
// averages different ray directions and march offsets.
static const uint Bayer4x4[16] = { 0u, 8u, 2u, 10u, 12u, 4u, 14u, 6u, 3u, 11u, 1u, 9u, 15u, 7u, 13u, 5u };

float2 SpatialNoise(uint2 Pixel) {
    float Index = float(Bayer4x4[(Pixel.y & 3u) * 4u + (Pixel.x & 3u)]) + float(Push.NoiseFrame % 64u) * 16.0;
    return frac(float2(0.5, 0.5) + Index * float2(0.7548776662, 0.5698402910));
}

// GGX visible-normal sample (Heitz 2018) around N for the view direction V (both unit, same space). Returns the
// sampled half vector.
float3 SampleGgxVisibleNormal(float3 N, float3 V, float Roughness, float2 Xi) {
    float Alpha = Roughness * Roughness;
    // Tangent frame around N.
    float3 Up = (abs(N.y) < 0.999) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 T1 = normalize(cross(Up, N));
    float3 T2 = cross(N, T1);
    float3 Vt = float3(dot(V, T1), dot(V, T2), dot(V, N));

    float3 Vh = normalize(float3(Alpha * Vt.x, Alpha * Vt.y, Vt.z));
    float LengthSquared = Vh.x * Vh.x + Vh.y * Vh.y;
    float3 B1 = (LengthSquared > 0.0) ? float3(-Vh.y, Vh.x, 0.0) * rsqrt(LengthSquared) : float3(1.0, 0.0, 0.0);
    float3 B2 = cross(Vh, B1);
    float R = sqrt(Xi.x);
    float Phi = 2.0 * Pi * Xi.y;
    float P1 = R * cos(Phi);
    float P2 = R * sin(Phi);
    float S = 0.5 * (1.0 + Vh.z);
    P2 = (1.0 - S) * sqrt(max(1.0 - P1 * P1, 0.0)) + S * P2;
    float3 Nh = P1 * B1 + P2 * B2 + sqrt(max(1.0 - P1 * P1 - P2 * P2, 0.0)) * Vh;
    float3 Ht = normalize(float3(Alpha * Nh.x, Alpha * Nh.y, max(Nh.z, 0.0)));
    return Ht.x * T1 + Ht.y * T2 + Ht.z * N;
}

float ThicknessAt(float ViewZ) {
    return Push.ThicknessM + ViewZ * ThicknessPerM;
}

// How far the scene surface at Uv lies in front of the ray point at depth RayZ (> 0 = the ray is behind it).
float DepthBehindScene(float2 Uv, float RayZ) {
    return RayZ - ViewDepthFromDevice(SampleDeviceDepth(Uv));
}

struct RayHit {
    bool Hit;
    float2 Uv;
    float T; // fraction of the ray length
};

// Marches from P along R (view space) for MaxDistanceM, stepping evenly in screen space.
RayHit TraceScreenRay(float3 P, float3 R, float Noise) {
    RayHit Result;
    Result.Hit = false;
    Result.Uv = float2(0.0, 0.0);
    Result.T = 1.0;

    float3 End = P + R * Push.MaxDistanceM;
    if (End.z <= Push.NearPlane) {
        // The ray leaves through the near plane: shorten it to stay in front of the camera.
        float T = (P.z - Push.NearPlane * 1.01) / max(P.z - End.z, 1e-6);
        End = P + (End - P) * saturate(T);
    }
    float2 StartUv = UvFromViewPosition(P);
    float2 EndUv = UvFromViewPosition(End);
    float RayPixels = length((EndUv - StartUv) / Push.DepthInverseResolution);
    if (RayPixels < 1.0) {
        return Result;
    }
    // Perspective-correct depth: 1 / z is linear in screen space.
    float StartInverseZ = 1.0 / P.z;
    float EndInverseZ = 1.0 / End.z;

    uint StepCount = max(Push.StepCount, 1u);
    float PreviousT = 0.0;
    for (uint Step = 0u; Step < StepCount; ++Step) {
        // Steps grow toward the far end: near hits need the precision, far ones are faded anyway.
        float Linear = (float(Step) + Noise) / float(StepCount);
        float T = Linear * Linear;
        // Skip the first pixel: it is the surface itself.
        if (T * RayPixels < 1.5) {
            PreviousT = T;
            continue;
        }
        float2 Uv = lerp(StartUv, EndUv, T);
        if (any(Uv < float2(0.0, 0.0)) || any(Uv > float2(1.0, 1.0))) {
            return Result;
        }
        float RayZ = 1.0 / lerp(StartInverseZ, EndInverseZ, T);
        float Behind = DepthBehindScene(Uv, RayZ);
        if (Behind > 0.0) {
            if (Behind > ThicknessAt(RayZ)) {
                // Passed behind a thin object (or under the depth buffer's view): not this surface. Keep marching.
                PreviousT = T;
                continue;
            }
            // Bisect between the last sample in front and this one.
            float Low = PreviousT;
            float High = T;
            for (uint Refine = 0u; Refine < RefineSteps; ++Refine) {
                float Mid = 0.5 * (Low + High);
                float2 MidUv = lerp(StartUv, EndUv, Mid);
                float MidZ = 1.0 / lerp(StartInverseZ, EndInverseZ, Mid);
                if (DepthBehindScene(MidUv, MidZ) > 0.0) {
                    High = Mid;
                } else {
                    Low = Mid;
                }
            }
            Result.Hit = true;
            Result.T = High;
            Result.Uv = lerp(StartUv, EndUv, High);
            return Result;
        }
        PreviousT = T;
    }
    return Result;
}

[shader("fragment")]
float4 TraceMain(FullscreenOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    uint2 Pixel = uint2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.OutputInverseResolution;
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return float4(0.0, 0.0, 0.0, 0.0); // sky
    }
    float4 NormalRoughness = SampleNormalRoughness(Uv);
    float Roughness = NormalRoughness.a;
    if (Roughness >= Push.MaxRoughness) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ViewFromWorldDirection(Globals, normalize(NormalRoughness.xyz));
    float3 V = normalize(-P);
    if (dot(N, V) <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 Noise = SpatialNoise(Pixel);
    float3 H = SampleGgxVisibleNormal(N, V, Roughness, Noise);
    float3 R = reflect(-V, H);
    if (dot(R, N) <= 0.0) {
        // The sample went below the surface: fall back to the mirror direction.
        R = reflect(-V, N);
    }
    // A slight push along the normal so the march does not start inside its own depth sample.
    float3 Start = P + N * (0.002 * P.z);
    RayHit Hit = TraceScreenRay(Start, R, frac(Noise.x + Noise.y));
    if (!Hit.Hit) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Rays that hit the back of a surface (inside a wall) see something the history does not show.
    float3 HitNormal = ViewFromWorldDirection(Globals, normalize(SampleNormalRoughness(Hit.Uv).xyz));
    if (dot(HitNormal, R) > 0.2) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Reproject the hit into last frame's TAA output.
    float3 HitView = ViewPositionFromUv(Hit.Uv, ViewDepthFromDevice(SampleDeviceDepth(Hit.Uv)));
    float3 HitPrevious = CameraRelativeFromViewPosition(Globals, HitView) + Push.CameraOriginDelta.xyz;
    float4 PreviousClip = mul(Globals.PreviousUnjitteredViewProj, float4(HitPrevious, 1.0));
    if (PreviousClip.w <= 1e-4) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float2 PreviousNdc = PreviousClip.xy / PreviousClip.w;
    float2 PreviousUv = float2(PreviousNdc.x * 0.5 + 0.5, 0.5 - PreviousNdc.y * 0.5);
    if (any(PreviousUv < float2(0.0, 0.0)) || any(PreviousUv > float2(1.0, 1.0))) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float3 Color = BindlessTextures[NonUniformResourceIndex(Push.HistoryBindless)].SampleLevel(PreviousUv, 0.0).rgb;
    if (any(isnan(Color)) || any(isinf(Color))) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float2 EdgeDistance = min(min(Hit.Uv, 1.0 - Hit.Uv), min(PreviousUv, 1.0 - PreviousUv));
    float EdgeFade = saturate(min(EdgeDistance.x, EdgeDistance.y) / ScreenEdgeFade);
    float RoughnessFade = 1.0 - smoothstep(Push.MaxRoughness * 0.75, Push.MaxRoughness, Roughness);
    float DistanceFade = 1.0 - smoothstep(0.7, 1.0, Hit.T);
    float Confidence = EdgeFade * RoughnessFade * DistanceFade;
    return float4(max(Color, float3(0.0, 0.0, 0.0)), Confidence);
}

// 3x3 blur of the raw trace, wider and stronger with roughness: a mirror keeps its sharp per-pixel result, a glossy
// surface averages neighbors on the same surface (similar depth and normal). The confidence is averaged the same way,
// so a reflection fades out softly where neighbors missed.
[shader("fragment")]
float4 ResolveMain(FullscreenOutput Input) : SV_Target0 {
    int2 Pixel = int2(Input.Position.xy);
    float2 Uv = (float2(Pixel) + 0.5) * Push.OutputInverseResolution;
    float CenterZ = ViewDepthFromDevice(SampleDeviceDepth(Uv));
    float4 CenterNormalRoughness = SampleNormalRoughness(Uv);
    float4 Center = BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(Uv, 0.0);
    float Spread = saturate(CenterNormalRoughness.a * 4.0);
    if (Spread <= 0.0) {
        return Center;
    }
    float DepthTolerance = max(CenterZ * 0.03, 0.01);
    float Radius = 1.0 + Spread; // pixels between taps

    float4 Sum = Center;
    float WeightSum = 1.0;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            if (Dx == 0 && Dy == 0) {
                continue;
            }
            float2 TapUv = Uv + float2(float(Dx), float(Dy)) * Radius * Push.OutputInverseResolution;
            float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
            float3 TapNormal = SampleNormalRoughness(TapUv).xyz;
            float Weight = Spread * saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) *
                           saturate(dot(TapNormal, CenterNormalRoughness.xyz) * 4.0 - 3.0);
            Sum += BindlessTextures[NonUniformResourceIndex(Push.SourceBindless)].SampleLevel(TapUv, 0.0) * Weight;
            WeightSum += Weight;
        }
    }
    return Sum / WeightSum;
}
