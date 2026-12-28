import Fullscreen;
import PbrCommon;
import SceneBindings;

struct ScreenReflectionsBindings {
    SamplerState LinearClamp;
    SamplerState NearestClamp;
    Texture2D NormalRoughness;
    Texture2D History;
    Texture2D Source;
    Texture2D Recent;
    Texture2D HitDistance;
    Texture2D Depth;
#ifdef REFLECTIONS_LIST_RAYS
    [format("rgba16f")] WTexture2D<float4> TracedColor;
    [format("r32f")] WTexture2D<float> TracedDistance;
    RWStructuredBuffer<uint> RayPixels;
    // The groups of the dispatch that traces the rays, then the number of rays.
    RWStructuredBuffer<uint> RayListSize;
#endif
};
[[vk::binding(0, 3)]] ParameterBlock<ScreenReflectionsBindings> Pass;

[[vk::push_constant]] ConstantBuffer<ScreenReflectionPushConstants> Push;

#include "ScreenSpace.slang"

// The centre of the depth pixel that a point of the picture stands for. The centre of a half resolution pixel lies
// between two depth pixels, where rounding would pick either.
float2 DepthPixelUv(float2 Uv) {
    return (floor(Uv / Push.Screen.InverseResolution - 0.25) + 0.5) * Push.Screen.InverseResolution;
}

PrepassSurface LoadPrepassSurface(float2 Uv) {
    return PrepassSurface.Unpack(
        Pass.NormalRoughness.SampleLevel(Pass.NearestClamp, Uv, 0.0));
}

bool IsGlassAt(float2 Uv) {
    return LoadPrepassSurface(Uv).IsGlass;
}

float4 SampleNormalRoughness(float2 Uv) {
    const PrepassSurface Surface = LoadPrepassSurface(Uv);
    return float4(Surface.Normal, Surface.Roughness);
}

bool IsLightSourceAt(float2 Uv) {
    return LoadPrepassSurface(Uv).IsLightSource;
}

float3 ScreenViewFromWorldDirection(GpuSceneGlobals Globals, float3 Direction) {
    float3 View = mul(Globals.CameraRelativeView, float4(Direction, 0.0)).xyz;
    return float3(View.x, View.y, -View.z);
}

// Each pixel walks its own low-discrepancy sequence over the frames, so the accumulated result settles.
float2 ReflectionNoise(uint2 Pixel) {
    const float2 Offset = float2(InterleavedGradientNoise(float2(Pixel)),
                                 InterleavedGradientNoise(float2(Pixel.yx) + float2(47.0, 17.0)));
    return frac(Offset + float(Push.NoiseFrame) * float2(0.7548776662, 0.5698402910));
}

// The outermost directions of the lobe hold little light, but a ray that finds a bright window there shows as a dot
// (T. Stachowiak, "Stochastic Screen-Space Reflections", SIGGRAPH 2015).
static const float SampledLobeShare = 0.9;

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
    float R = sqrt(Xi.x * SampledLobeShare);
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
    return Push.ThicknessM + ViewZ * Push.ThicknessPerM;
}

float DepthBehindScene(float2 Uv, float RayZ) {
    return RayZ - ViewDepthFromDevice(SampleDeviceDepth(Uv));
}

[shader("fragment")]
float CopyDepthMain(FullscreenOutput Input) : SV_Depth {
    return SampleDeviceDepth(Input.Uv);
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
    if (End.z <= Push.Screen.NearPlane) {
        float T = (P.z - Push.Screen.NearPlane * 1.01) / max(P.z - End.z, 1e-6);
        End = P + (End - P) * saturate(T);
    }
    float2 StartUv = UvFromScreenView(P);
    float2 EndUv = UvFromScreenView(End);
    float RayPixels = length((EndUv - StartUv) / Push.Screen.InverseResolution);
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

struct ReflectionRay {
    bool Valid;
    float3 Start;
    float3 Direction;
    float Noise;
    float RoughnessFade;
    float3 MirrorDirection;
    float Roughness;
    float3 Normal;
};

// Rougher surfaces hand over to the reflection probes. Glass does not: a pane covers few pixels, and the probe would
// show as a bright rim where dirt makes the pane rougher.
float TracedShare(float Roughness, bool Glass) {
    return Glass ? 1.0 : 1.0 - smoothstep(Push.MaxRoughness * 0.75, Push.MaxRoughness, Roughness);
}

static const float SamePlaneDistanceShare = 0.01;

// How surely a tap lies on the plane of the pixel, which holds for a floor seen at a flat angle too.
float SamePlaneShare(float3 TapPosition, float3 Position, float3 ViewNormal) {
    const float Tolerance = max(Position.z * SamePlaneDistanceShare, 0.005);
    return saturate(1.0 - abs(dot(TapPosition - Position, ViewNormal)) / Tolerance);
}

// How far two surfaces reflect the same directions, from the angle between them and how rough they are.
float SameLobeShare(float4 TapNormalRoughness, float4 CenterNormalRoughness) {
    return saturate(dot(TapNormalRoughness.xyz, CenterNormalRoughness.xyz) * 4.0 - 3.0) *
           saturate(1.0 - abs(TapNormalRoughness.a - CenterNormalRoughness.a) * 4.0);
}

// Where the GPU traces rays, the pixels of a block take turns on a rough surface, one each frame: the rougher it is, the
// less its reflection changes from pixel to pixel. A block is two pixels wide above the first roughness and four above
// the second.
static const float SharedRayRoughness = 0.4;
static const float WidelySharedRayRoughness = 0.6;

// Whether the ray of `Candidate` also serves a pixel at `Position`, which holds where both show the same surface.
bool ServesPixel(uint2 Candidate, float3 Position, float3 ViewNormal, float4 NormalRoughness) {
    const float2 Uv = DepthPixelUv((float2(Candidate) + 0.5) * Push.OutputInverseResolution);
    if (any(Uv > 1.0)) {
        return false;
    }
    const float3 CandidatePosition = ScreenViewFromUv(Uv, ViewDepthFromDevice(SampleDeviceDepth(Uv)));
    const float4 CandidateNormalRoughness = SampleNormalRoughness(Uv);
    const float Share = SamePlaneShare(CandidatePosition, Position, ViewNormal) *
                        SameLobeShare(CandidateNormalRoughness, NormalRoughness);
    return Share > 0.5 && CandidateNormalRoughness.a < Push.MaxRoughness;
}

// The pixel whose ray this frame serves `Pixel`. A pixel whose neighbour shows another surface, as on a thin bar or at
// an edge, traces for itself.
uint2 FindRayPixel(uint2 Pixel, float3 Position, float3 ViewNormal, float4 NormalRoughness) {
    const uint2 Order[4] = { uint2(0u, 0u), uint2(1u, 1u), uint2(1u, 0u), uint2(0u, 1u) };
    if (NormalRoughness.a <= SharedRayRoughness) {
        return Pixel;
    }
    const uint2 InPair = Order[Push.NoiseFrame & 3u];
    if (NormalRoughness.a > WidelySharedRayRoughness) {
        const uint2 Candidate = (Pixel & ~3u) + Order[(Push.NoiseFrame >> 2u) & 3u] + InPair * 2u;
        if (all(Candidate == Pixel) || ServesPixel(Candidate, Position, ViewNormal, NormalRoughness)) {
            return Candidate;
        }
    }
    const uint2 Candidate = (Pixel & ~1u) + InPair;
    return ServesPixel(Candidate, Position, ViewNormal, NormalRoughness) ? Candidate : Pixel;
}

// `Sparse` leaves out the pixels whose neighbour traces for them.
ReflectionRay MakeReflectionRay(GpuSceneGlobals Globals, uint2 Pixel, bool Sparse) {
    ReflectionRay Ray;
    Ray.Valid = false;
    Ray.Start = float3(0.0, 0.0, 0.0);
    Ray.Direction = float3(0.0, 0.0, 1.0);
    Ray.Noise = 0.0;
    Ray.RoughnessFade = 0.0;
    Ray.MirrorDirection = float3(0.0, 0.0, 1.0);
    Ray.Roughness = 1.0;
    Ray.Normal = float3(0.0, 0.0, -1.0);
    float2 Uv = DepthPixelUv((float2(Pixel) + 0.5) * Push.OutputInverseResolution);
    float DeviceDepth = SampleDeviceDepth(Uv);
    if (DeviceDepth >= 1.0) {
        return Ray;
    }
    float4 NormalRoughness = SampleNormalRoughness(Uv);
    float Roughness = NormalRoughness.a;
    const float Share = TracedShare(Roughness, IsGlassAt(Uv));
    if (Share <= 0.0) {
        return Ray;
    }
    float3 P = ScreenViewFromUv(Uv, ViewDepthFromDevice(DeviceDepth));
    float3 N = ScreenViewFromWorldDirection(Globals, normalize(NormalRoughness.xyz));
    float3 V = TowardEye(P);
    if (dot(N, V) <= 0.0 || (Sparse && any(FindRayPixel(Pixel, P, N, NormalRoughness) != Pixel))) {
        return Ray;
    }

    float2 Noise = ReflectionNoise(Pixel);
    float3 H = SampleGgxVisibleNormal(N, V, Roughness, Noise);
    float3 R = reflect(-V, H);
    if (dot(R, N) <= 0.0) {
        R = reflect(-V, N);
    }
    Ray.Valid = true;
    Ray.Start = P + N * (0.002 * P.z);
    Ray.Direction = R;
    Ray.Noise = frac(Noise.x + Noise.y);
    Ray.MirrorDirection = reflect(-V, N);
    Ray.Roughness = Roughness;
    Ray.Normal = N;
    Ray.RoughnessFade = Share;
    return Ray;
}

bool FindPreviousUv(GpuSceneGlobals Globals, float3 P, out float2 PreviousUv) {
    const float3 Previous = CameraRelativeFromScreenView(Globals, P) + Push.CameraOriginDelta.xyz;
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

// The finished colour of the visible point `HitView`, taken from the last frame. Its alpha is 0 where the last frame
// does not show the side that a ray along `RayDirection` hits, and falls off towards the edges of the picture.
float4 SampleLastFrame(GpuSceneGlobals Globals, float3 HitView, float2 HitUv, float3 RayDirection) {
    const float3 HitNormal = ScreenViewFromWorldDirection(Globals, normalize(SampleNormalRoughness(HitUv).xyz));
    float2 PreviousUv;
    if (dot(HitNormal, RayDirection) > 0.2 || !FindPreviousUv(Globals, HitView, PreviousUv)) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float3 Color =
        Pass.History.SampleLevel(Pass.LinearClamp, PreviousUv, 0.0).rgb;
    if (any(isnan(Color)) || any(isinf(Color))) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 EdgeDistance = min(min(HitUv, 1.0 - HitUv), min(PreviousUv, 1.0 - PreviousUv));
    const float EdgeFade = saturate(min(EdgeDistance.x, EdgeDistance.y) / Push.ScreenEdgeFade);
    return float4(max(Color, float3(0.0, 0.0, 0.0)), EdgeFade);
}

ReflectionOutput SampleScreenHit(GpuSceneGlobals Globals, ReflectionRay Ray) {
    const RayHit Hit = TraceScreenRay(Ray.Start, Ray.Direction, Ray.Noise);
    // The image shows the whole glow of a light's mesh; only a ray can tell how much of it the light leaves over.
    if (!Hit.Hit || IsLightSourceAt(Hit.Uv)) {
        return NoReflection();
    }
    const float3 HitView = ScreenViewFromUv(Hit.Uv, ViewDepthFromDevice(SampleDeviceDepth(Hit.Uv)));
    ReflectionOutput Out;
    Out.HitDistance = length(HitView - Ray.Start);
    Out.Color = SampleLastFrame(Globals, HitView, Hit.Uv, Ray.Direction);
    if (Out.Color.a <= 0.0) {
        return NoReflection();
    }
    Out.Color.a *= 1.0 - smoothstep(0.7, 1.0, Out.HitDistance / Push.MaxDistanceM);
    return Out;
}

[shader("fragment")]
ReflectionOutput TraceMain(FullscreenOutput Input) {
    GpuSceneGlobals Globals = Scene.Globals[0];
    const ReflectionRay Ray = MakeReflectionRay(Globals, uint2(Input.Position.xy), false);
    if (!Ray.Valid) {
        return NoReflection();
    }
    ReflectionOutput Reflection = SampleScreenHit(Globals, Ray);
    Reflection.Color.a *= Ray.RoughnessFade;
    Reflection.Color.rgb *= Reflection.Color.a;
    return Reflection;
}

static const float AccumulatedShare = 0.93;
static const float RecentShare = 0.8;
static const float RecentClampSigma = 2.0;
static const float SameSurfaceDepthShare = 0.1;
static const uint RecentTapCount = 8u;
// The disc is narrower than the lobe because the blur of each frame adds to the blur of the frames before.
static const float RecentRadiusLobeShare = 0.25;
static const float RecentRadiusMinPixels = 1.5;
static const float RecentRadiusMaxPixels = 16.0;

float4 LoadReflection(Texture2D Reflection, float2 Uv) {
    return Reflection.SampleLevel(Pass.LinearClamp, Uv, 0.0);
}

struct AccumulatedReflection {
    float4 Color : SV_Target0;
    // The colour of the last few frames, and the view depth of the surface it belongs to.
    float4 RecentAndDepth : SV_Target1;
};

// How far around a pixel the surface reflects much the same spot of what lies `HitDistance` away. A ray that hit
// nothing has a distance of 0 and looks into the far distance.
float LobeRadiusPixels(float Roughness, float ViewZ, float HitDistance) {
    const float PixelsPerRadian = 0.5 / (Push.OutputInverseResolution.y * Push.Screen.HalfSlope.y);
    const float DistanceShare = (HitDistance > 0.0) ? HitDistance / (HitDistance + ViewZ) : 1.0;
    return Roughness * Roughness * PixelsPerRadian * DistanceShare;
}

// The colour is the mean of the pixels with an alpha, so a pixel without a ray takes no part in it.
float4 FilterTrace(float2 Uv, float3 Position, float3 ViewNormal, float4 CenterNormalRoughness, float Spread) {
    // Half a pixel off the grid the sampler blends two pixels, so the taps leave no gaps.
    const float Radius = 1.0 + 0.5 * Spread;
    float4 Sum = LoadReflection(Pass.Source, Uv);
    float WeightSum = 1.0;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            if (Dx == 0 && Dy == 0) {
                continue;
            }
            const float2 TapUv = Uv + float2(float(Dx), float(Dy)) * Radius * Push.OutputInverseResolution;
            const float2 TapDepthUv = DepthPixelUv(TapUv);
            const float TapZ = ViewDepthFromDevice(SampleDeviceDepth(TapDepthUv));
            const float3 TapPosition = ScreenViewFromUv(TapDepthUv, TapZ);
            const float Weight = Spread * SamePlaneShare(TapPosition, Position, ViewNormal) *
                                 SameLobeShare(SampleNormalRoughness(TapDepthUv), CenterNormalRoughness);
            Sum += LoadReflection(Pass.Source, TapUv) * Weight;
            WeightSum += Weight;
        }
    }
    return float4(Sum.rgb / max(Sum.a, 1e-4), Sum.a / WeightSum);
}

bool IsSameSurfaceDepth(float PreviousZ, float ViewZ) {
    return abs(PreviousZ - ViewZ) <= ViewZ * SameSurfaceDepthShare;
}

// A pixel on a thin bar shows the bar in one frame and the wall behind it in the next, so the surface may have been
// seen by a neighbour in the last frame. Returns where, or `HistoryUv` where the surface was not seen at all.
float2 FindSurfaceInHistory(float2 HistoryUv, float ViewZ) {
    if (IsSameSurfaceDepth(LoadReflection(Pass.Recent, HistoryUv).a, ViewZ)) {
        return HistoryUv;
    }
    const float2 Middle = (floor(HistoryUv / Push.OutputInverseResolution) + 0.5) * Push.OutputInverseResolution;
    float2 Closest = HistoryUv;
    float ClosestGap = ViewZ * SameSurfaceDepthShare;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            const float2 TapUv = Middle + float2(float(Dx), float(Dy)) * Push.OutputInverseResolution;
            const float Gap = abs(LoadReflection(Pass.Recent, TapUv).a - ViewZ);
            if (Gap < ClosestGap) {
                Closest = TapUv;
                ClosestGap = Gap;
            }
        }
    }
    return Closest;
}

// Filters the noisy trace over its neighbours and over the frames. The long history is held to the range of the last
// few frames around the pixel, so light that is gone fades fast and light that few rays reach is kept.
// `Sparse` tells that rays traced the reflection, see SharedRayRoughness.
AccumulatedReflection ResolveReflection(FullscreenOutput Input, bool Sparse) {
    const float2 Uv = (float2(int2(Input.Position.xy)) + 0.5) * Push.OutputInverseResolution;
    const float2 CenterUv = DepthPixelUv(Uv);
    const float CenterDepth = SampleDeviceDepth(CenterUv);
    const float CenterZ = ViewDepthFromDevice(CenterDepth);
    if (CenterDepth >= 1.0) {
        AccumulatedReflection OfSky;
        OfSky.Color = float4(0.0, 0.0, 0.0, 0.0);
        OfSky.RecentAndDepth = float4(0.0, 0.0, 0.0, CenterZ);
        return OfSky;
    }
    const float4 CenterNormalRoughness = SampleNormalRoughness(CenterUv);
    // A mirror has no noise, so it takes neither neighbours nor history.
    const float Spread = saturate(CenterNormalRoughness.a * 4.0);
    float HistoryShare = saturate(CenterNormalRoughness.a * 10.0);
    const GpuSceneGlobals Globals = Scene.Globals[0];
    const float3 P = ScreenViewFromUv(CenterUv, CenterZ);
    const float3 ViewNormal = ScreenViewFromWorldDirection(Globals, CenterNormalRoughness.xyz);
    const float ReflectedShare = TracedShare(CenterNormalRoughness.a, IsGlassAt(CenterUv));
    float4 Current = FilterTrace(Uv, P, ViewNormal, CenterNormalRoughness, Spread);
    const bool HasRay = Current.a > 0.0;
    // Every ray finds a colour, so the alpha of the trace only tells which pixels have a ray.
    if (Sparse) {
        Current.a = HasRay ? ReflectedShare : 0.0;
    }
    AccumulatedReflection Out;
    Out.Color = Current;
    Out.RecentAndDepth = float4(Current.rgb, CenterZ);
    if (Push.HasHistory == 0u) {
        return Out;
    }

    const uint2 Pixel = uint2(Input.Position.xy);
    const uint2 RayPixel = Sparse ? FindRayPixel(Pixel, P, ViewNormal, CenterNormalRoughness) : Pixel;
    const float HitDistance =
        LoadReflection(Pass.HitDistance, (float2(RayPixel) + 0.5) * Push.OutputInverseResolution).r;
    float2 PreviousUv;
    if (!FindPreviousUv(Globals, P - TowardEye(P) * HitDistance, PreviousUv)) {
        return Out;
    }
    // Both ends of the motion leave the jitter out, so a still camera reads the same texel and nothing blurs.
    const float2 SeenUv = PreviousUv + Uv - CenterUv + float2(Push.Screen.JitterNdc.x, -Push.Screen.JitterNdc.y) * 0.5;
    const float2 HistoryUv = FindSurfaceInHistory(SeenUv, CenterZ);
    const float4 PreviousRecent = LoadReflection(Pass.Recent, HistoryUv);
    if (!IsSameSurfaceDepth(PreviousRecent.a, CenterZ)) {
        return Out;
    }

    // The taps are compared where they lay in the last frame, so a moving camera does not tell them apart.
    const float3 RecentPosition = ScreenViewFromUv(CenterUv, PreviousRecent.a);
    float3 Sum = PreviousRecent.rgb;
    float3 SquareSum = PreviousRecent.rgb * PreviousRecent.rgb;
    float WeightSum = 1.0;
    // A disc that turns from frame to frame, and the same way for every pixel, so the texture cache serves its taps.
    // Over the frames it leaves no gaps.
    const float WantedRadius = LobeRadiusPixels(CenterNormalRoughness.a, CenterZ, HitDistance) * RecentRadiusLobeShare;
    const float DiscRadius = clamp(WantedRadius, RecentRadiusMinPixels, RecentRadiusMaxPixels);
    const float FirstAngle = 2.0 * Pi * frac(float(Push.NoiseFrame) * 0.61803399);
    for (uint Item = 0u; Item < RecentTapCount; ++Item) {
        const float Angle = FirstAngle + float(Item) * 2.39996323;
        const float Distance = sqrt((float(Item) + 0.5) / float(RecentTapCount)) * DiscRadius;
        const float2 Offset = float2(cos(Angle), sin(Angle)) * Distance * Push.OutputInverseResolution;
        const float4 Tap = LoadReflection(Pass.Recent, HistoryUv + Offset);
        const float Weight = SamePlaneShare(ScreenViewFromUv(CenterUv + Offset, Tap.a), RecentPosition, ViewNormal) *
                             SameLobeShare(SampleNormalRoughness(DepthPixelUv(Uv + Offset)), CenterNormalRoughness);
        Sum += Tap.rgb * Weight;
        SquareSum += Tap.rgb * Tap.rgb * Weight;
        WeightSum += Weight;
    }
    const float3 Mean = Sum / WeightSum;
    const float3 Range = sqrt(max(SquareSum / WeightSum - Mean * Mean, float3(0.0, 0.0, 0.0))) * RecentClampSigma;
    float4 History = LoadReflection(Pass.History, HistoryUv);
    // The place the reflection was seen at before can belong to a neighbour too rough to trace, which holds no light.
    HistoryShare *= saturate(History.a / max(Current.a, 1e-4));
    // A reflection moves across its surface as the camera moves, so at the shore of a puddle the history can come from
    // the rougher road beside it, whose blurred light would draw a line along the shore.
    float2 SurfaceUv;
    if (Spread < 1.0 && FindPreviousUv(Globals, P, SurfaceUv)) {
        // The history blends four pixels, and one rough pixel among them is enough.
        float Roughest = 0.0;
        for (uint Corner = 0u; Corner < 4u; ++Corner) {
            const float2 Side = float2(float(Corner & 1u), float(Corner >> 1u)) - 0.5;
            const float2 CornerUv = Uv + PreviousUv - SurfaceUv + Side * Push.OutputInverseResolution;
            Roughest = max(Roughest, SampleNormalRoughness(DepthPixelUv(CornerUv)).a);
        }
        // The rougher the pixel itself, the more it needs the history against noise.
        HistoryShare *= 1.0 - saturate((Roughest - CenterNormalRoughness.a) * 4.0) * (1.0 - Spread);
    }
    History.rgb = clamp(History.rgb, Mean - Range, Mean + Range);
    // The history takes in the neighbours again each frame, so a rare bright ray spreads out over many pixels instead
    // of staying a dot. Close to what it reflects a surface shows it sharp, so there the neighbours stay out.
    const float BlurShare = Spread * saturate(WantedRadius / RecentRadiusMinPixels);
    History.rgb = lerp(History.rgb, Mean, BlurShare);
    // The new frame spreads the same way, or a bright ray would show as a dot in the frame it arrives.
    const float3 SpreadCurrent = lerp(Current.rgb, Mean, BlurShare * HistoryShare);
    // A thin rough part has no ray of its own in some frames and keeps what it had.
    const bool KeepsHistory = Sparse && !HasRay;
    Out.Color = lerp(float4(SpreadCurrent, Current.a), History, KeepsHistory ? 1.0 : AccumulatedShare * HistoryShare);
    Out.Color.a = min(Out.Color.a, ReflectedShare);
    Out.RecentAndDepth.rgb =
        lerp(Current.rgb, lerp(PreviousRecent.rgb, Mean, BlurShare), KeepsHistory ? 1.0 : RecentShare * HistoryShare);
    return Out;
}

[shader("fragment")]
AccumulatedReflection ResolveMain(FullscreenOutput Input) {
    return ResolveReflection(Input, false);
}

[shader("fragment")]
AccumulatedReflection ResolveRaysMain(FullscreenOutput Input) {
    return ResolveReflection(Input, true);
}
