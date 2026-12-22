import PbrCommon;

struct ScreenReflectionPushConstants {
    uint GlobalsBindless;
    uint DepthBindless;
    uint NormalRoughnessBindless;
    // What the pass reads from the frame before: the image for the trace, the reflections for the resolve.
    uint HistoryBindless;
    uint SourceBindless;
    uint StepCount;
    uint NoiseFrame;
    float MaxRoughness;
    float2 DepthInverseResolution;
    float2 OutputInverseResolution;
    float NearPlane;
    float FarPlane;
    float HalfSlopeX;
    float HalfSlopeY;
    float MaxDistanceM;
    float ThicknessM;
    float2 JitterNdc;
    float4 CameraOriginDelta;
    uint RefineStepCount;
    float ScreenEdgeFade;
    float ThicknessPerM;
    uint Orthographic;
    float HalfOffsetX;
    float HalfOffsetY;
    uint RecentBindless;
    uint HitDistanceBindless;
};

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

float2 HalfExtentAt(float ViewZ) {
    return float2(Push.HalfSlopeX, Push.HalfSlopeY) * ViewZ + float2(Push.HalfOffsetX, Push.HalfOffsetY);
}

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

float3 ViewFromWorldDirection(GpuSceneGlobals Globals, float3 Direction) {
    float3 EngineView = mul(Globals.CameraRelativeView, float4(Direction, 0.0)).xyz;
    return float3(EngineView.x, EngineView.y, -EngineView.z);
}

float3 CameraRelativeFromViewPosition(GpuSceneGlobals Globals, float3 P) {
    return mul(float4(P.x, P.y, -P.z, 0.0), Globals.CameraRelativeView).xyz;
}

float InterleavedGradientNoise(float2 Pixel) {
    return frac(52.9829189 * frac(dot(Pixel, float2(0.06711056, 0.00583715))));
}

// Each pixel walks its own low-discrepancy sequence over the frames, so the accumulated result settles.
float2 ReflectionNoise(uint2 Pixel) {
    const float2 Offset = float2(InterleavedGradientNoise(float2(Pixel)),
                                 InterleavedGradientNoise(float2(Pixel.yx) + float2(47.0, 17.0)));
    return frac(Offset + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));
}

float3 SampleGgxVisibleNormal(float3 N, float3 V, float Roughness, float2 Xi) {
    float Alpha = Roughness * Roughness;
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

// How likely SampleGgxVisibleNormal is to reflect a ray along this direction, per steradian.
float VisibleNormalPdf(float3 N, float3 V, float3 H, float Roughness) {
    const float Alpha = max(Roughness * Roughness, 1e-3);
    const float NdotV = max(dot(N, V), 1e-3);
    const float Lambda = sqrt(Alpha * Alpha + (1.0 - Alpha * Alpha) * NdotV * NdotV);
    const float NdotH = saturate(dot(N, H));
    const float Base = NdotH * NdotH * (Alpha * Alpha - 1.0) + 1.0;
    const float Distribution = Alpha * Alpha / (Pi * Base * Base);
    return Distribution / (2.0 * (NdotV + Lambda));
}

float ThicknessAt(float ViewZ) {
    return Push.ThicknessM + ViewZ * Push.ThicknessPerM;
}

float DepthBehindScene(float2 Uv, float RayZ) {
    return RayZ - ViewDepthFromDevice(SampleDeviceDepth(Uv));
}

struct RayHit {
    bool Hit;
    float2 Uv;
    float T;
};

RayHit TraceScreenRay(float3 P, float3 R, float Noise) {
    RayHit Result;
    Result.Hit = false;
    Result.Uv = float2(0.0, 0.0);
    Result.T = 1.0;

    float3 End = P + R * Push.MaxDistanceM;
    if (End.z <= Push.NearPlane) {
        float T = (P.z - Push.NearPlane * 1.01) / max(P.z - End.z, 1e-6);
        End = P + (End - P) * saturate(T);
    }
    float2 StartUv = UvFromViewPosition(P);
    float2 EndUv = UvFromViewPosition(End);
    float RayPixels = length((EndUv - StartUv) / Push.DepthInverseResolution);
    if (RayPixels < 1.0) {
        return Result;
    }
    float StartInverseZ = 1.0 / P.z;
    float EndInverseZ = 1.0 / End.z;

    uint StepCount = max(Push.StepCount, 1u);
    float PreviousT = 0.0;
    for (uint Step = 0u; Step <= StepCount; ++Step) {
        float Linear = min((float(Step) + Noise) / float(StepCount), 1.0);
        float T = Linear * Linear;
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
            float PreviousZ = 1.0 / lerp(StartInverseZ, EndInverseZ, PreviousT);
            if (Behind > ThicknessAt(RayZ) + max(RayZ - PreviousZ, 0.0)) {
                PreviousT = T;
                continue;
            }
            float Low = PreviousT;
            float High = T;
            for (uint Refine = 0u; Refine < Push.RefineStepCount; ++Refine) {
                float Mid = 0.5 * (Low + High);
                float2 MidUv = lerp(StartUv, EndUv, Mid);
                float MidZ = 1.0 / lerp(StartInverseZ, EndInverseZ, Mid);
                if (DepthBehindScene(MidUv, MidZ) > 0.0) {
                    High = Mid;
                } else {
                    Low = Mid;
                }
            }
            float HitZ = 1.0 / lerp(StartInverseZ, EndInverseZ, High);
            if (DepthBehindScene(lerp(StartUv, EndUv, High), HitZ) > ThicknessAt(HitZ)) {
                PreviousT = T;
                continue;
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

// About how many rays the filter and the history average for one pixel.
static const float AccumulatedRayCount = 32.0;

struct ReflectionRay {
    bool Valid;
    float3 Start;
    float3 Direction;
    float Noise;
    float RoughnessFade;
    float SolidAngle;
};

ReflectionRay MakeReflectionRay(GpuSceneGlobals Globals, uint2 Pixel) {
    ReflectionRay Ray;
    Ray.Valid = false;
    Ray.Start = float3(0.0, 0.0, 0.0);
    Ray.Direction = float3(0.0, 0.0, 1.0);
    Ray.Noise = 0.0;
    Ray.RoughnessFade = 0.0;
    Ray.SolidAngle = 0.0;
    float2 Uv = (float2(Pixel) + 0.5) * Push.OutputInverseResolution;
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return Ray;
    }
    float4 NormalRoughness = SampleNormalRoughness(Uv);
    float Roughness = NormalRoughness.a;
    if (Roughness >= Push.MaxRoughness) {
        return Ray;
    }
    float3 P = ViewPositionFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ViewFromWorldDirection(Globals, normalize(NormalRoughness.xyz));
    float3 V = TowardEye(P);
    if (dot(N, V) <= 0.0) {
        return Ray;
    }

    float2 Noise = ReflectionNoise(Pixel);
    float3 H = SampleGgxVisibleNormal(N, V, Roughness, Noise);
    float3 R = reflect(-V, H);
    if (dot(R, N) <= 0.0) {
        H = N;
        R = reflect(-V, N);
    }
    Ray.Valid = true;
    Ray.Start = P + N * (0.002 * P.z);
    Ray.Direction = R;
    Ray.Noise = frac(Noise.x + Noise.y);
    Ray.SolidAngle = 1.0 / (AccumulatedRayCount * max(VisibleNormalPdf(N, V, H, Roughness), 1e-4));
    Ray.RoughnessFade = 1.0 - smoothstep(Push.MaxRoughness * 0.75, Push.MaxRoughness, Roughness);
    return Ray;
}

bool FindPreviousUv(GpuSceneGlobals Globals, float3 P, out float2 PreviousUv) {
    const float3 Previous = CameraRelativeFromViewPosition(Globals, P) + Push.CameraOriginDelta.xyz;
    const float4 Clip = mul(Globals.PreviousUnjitteredViewProj, float4(Previous, 1.0));
    PreviousUv = float2(0.0, 0.0);
    if (Clip.w <= 1e-4) {
        return false;
    }
    const float2 Ndc = Clip.xy / Clip.w;
    PreviousUv = float2(Ndc.x * 0.5 + 0.5, 0.5 - Ndc.y * 0.5);
    return all(PreviousUv >= float2(0.0, 0.0)) && all(PreviousUv <= float2(1.0, 1.0));
}

struct ReflectionOutput {
    float4 Color : SV_Target0;
    float HitDistance : SV_Target1;
};

ReflectionOutput NoReflection() {
    ReflectionOutput Out;
    Out.Color = float4(0.0, 0.0, 0.0, 0.0);
    Out.HitDistance = 0.0;
    return Out;
}

ReflectionOutput SampleScreenHit(GpuSceneGlobals Globals, ReflectionRay Ray) {
    const float3 Start = Ray.Start;
    const float3 R = Ray.Direction;
    RayHit Hit = TraceScreenRay(Start, R, Ray.Noise);
    if (!Hit.Hit) {
        return NoReflection();
    }

    float3 HitNormal = ViewFromWorldDirection(Globals, normalize(SampleNormalRoughness(Hit.Uv).xyz));
    if (dot(HitNormal, R) > 0.2) {
        return NoReflection();
    }

    float3 HitView = ViewPositionFromUv(Hit.Uv, ViewDepthFromDevice(SampleDeviceDepth(Hit.Uv)));
    float2 PreviousUv;
    if (!FindPreviousUv(Globals, HitView, PreviousUv)) {
        return NoReflection();
    }
    float3 Color = BindlessTextures[NonUniformResourceIndex(Push.HistoryBindless)].SampleLevel(PreviousUv, 0.0).rgb;
    if (any(isnan(Color)) || any(isinf(Color))) {
        return NoReflection();
    }

    float2 EdgeDistance = min(min(Hit.Uv, 1.0 - Hit.Uv), min(PreviousUv, 1.0 - PreviousUv));
    float EdgeFade = saturate(min(EdgeDistance.x, EdgeDistance.y) / Push.ScreenEdgeFade);
    ReflectionOutput Out;
    Out.HitDistance = length(HitView - Start);
    float DistanceFade = 1.0 - smoothstep(0.7, 1.0, Out.HitDistance / Push.MaxDistanceM);
    Out.Color = float4(max(Color, float3(0.0, 0.0, 0.0)), EdgeFade * DistanceFade);
    return Out;
}

[shader("fragment")]
ReflectionOutput TraceMain(FullscreenOutput Input) {
    GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy));
    if (!Ray.Valid) {
        return NoReflection();
    }
    ReflectionOutput Reflection = SampleScreenHit(Globals, Ray);
    Reflection.Color.a *= Ray.RoughnessFade;
    return Reflection;
}

static const float AccumulatedShare = 0.93;
static const float RecentShare = 0.8;
static const float RecentClampSigma = 2.0;
static const float SameSurfaceDepthShare = 0.1;

float4 LoadReflection(uint Bindless, float2 Uv) {
    return BindlessTextures[NonUniformResourceIndex(Bindless)].SampleLevel(Uv, 0.0);
}

struct AccumulatedReflection {
    float4 Color : SV_Target0;
    // The colour of the last few frames, and the view depth of the surface it belongs to.
    float4 RecentAndDepth : SV_Target1;
};

float4 FilterTrace(float2 Uv, float CenterZ, float4 CenterNormalRoughness, float Spread) {
    const float DepthTolerance = max(CenterZ * 0.03, 0.01);
    const float Radius = 1.0 + Spread;
    float4 Sum = LoadReflection(Push.SourceBindless, Uv);
    float WeightSum = 1.0;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            if (Dx == 0 && Dy == 0) {
                continue;
            }
            const float2 TapUv = Uv + float2(float(Dx), float(Dy)) * Radius * Push.OutputInverseResolution;
            const float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapUv));
            const float3 TapNormal = SampleNormalRoughness(TapUv).xyz;
            const float Weight = Spread * saturate(1.0 - abs(TapZ - CenterZ) / DepthTolerance) *
                                 saturate(dot(TapNormal, CenterNormalRoughness.xyz) * 4.0 - 3.0);
            Sum += LoadReflection(Push.SourceBindless, TapUv) * Weight;
            WeightSum += Weight;
        }
    }
    return Sum / WeightSum;
}

// Filters the noisy trace over its neighbours and over the frames. The long history is held to the range of the last
// few frames around the pixel, so light that is gone fades fast and light that few rays reach is kept.
[shader("fragment")]
AccumulatedReflection ResolveMain(FullscreenOutput Input) {
    const float2 Uv = (float2(int2(Input.Position.xy)) + 0.5) * Push.OutputInverseResolution;
    const float CenterZ = ViewDepthFromDevice(SampleDeviceDepth(Uv));
    const float4 CenterNormalRoughness = SampleNormalRoughness(Uv);
    // A mirror has no noise, so it takes neither neighbours nor history.
    const float Spread = saturate(CenterNormalRoughness.a * 4.0);
    const float HistoryShare = saturate(CenterNormalRoughness.a * 10.0);
    const float4 Current = FilterTrace(Uv, CenterZ, CenterNormalRoughness, Spread);
    AccumulatedReflection Out;
    Out.Color = Current;
    Out.RecentAndDepth = float4(Current.rgb, CenterZ);
    if (Push.HistoryBindless == 0xFFFFFFFFu) {
        return Out;
    }

    const GpuSceneGlobals Globals = SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBindless)][0];
    const float HitDistance = LoadReflection(Push.HitDistanceBindless, Uv).r;
    const float3 P = ViewPositionFromUv(Uv, CenterZ);
    float2 PreviousUv;
    if (!FindPreviousUv(Globals, P - TowardEye(P) * HitDistance, PreviousUv)) {
        return Out;
    }
    // Both ends of the motion leave the jitter out, so a still camera reads the same texel and nothing blurs.
    const float2 HistoryUv = PreviousUv + float2(Push.JitterNdc.x, -Push.JitterNdc.y) * 0.5;
    const float DepthTolerance = CenterZ * SameSurfaceDepthShare;
    const float4 PreviousRecent = LoadReflection(Push.RecentBindless, HistoryUv);
    if (abs(PreviousRecent.a - CenterZ) > DepthTolerance) {
        return Out;
    }

    float3 Sum = PreviousRecent.rgb;
    float3 SquareSum = PreviousRecent.rgb * PreviousRecent.rgb;
    float WeightSum = 1.0;
    for (int Dy = -2; Dy <= 2; ++Dy) {
        for (int Dx = -2; Dx <= 2; ++Dx) {
            const float2 TapUv = HistoryUv + float2(float(Dx), float(Dy)) * 2.0 * Push.OutputInverseResolution;
            const float4 Tap = LoadReflection(Push.RecentBindless, TapUv);
            if ((Dx != 0 || Dy != 0) && abs(Tap.a - CenterZ) <= DepthTolerance) {
                Sum += Tap.rgb;
                SquareSum += Tap.rgb * Tap.rgb;
                WeightSum += 1.0;
            }
        }
    }
    const float3 Mean = Sum / WeightSum;
    const float3 Range = sqrt(max(SquareSum / WeightSum - Mean * Mean, float3(0.0, 0.0, 0.0))) * RecentClampSigma;
    float4 History = LoadReflection(Push.HistoryBindless, HistoryUv);
    History.rgb = clamp(History.rgb, Mean - Range, Mean + Range);
    Out.Color = lerp(Current, History, AccumulatedShare * HistoryShare);
    Out.RecentAndDepth.rgb = lerp(Current.rgb, PreviousRecent.rgb, RecentShare * HistoryShare);
    return Out;
}
