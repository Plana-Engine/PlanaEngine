import Fullscreen;
import GpuTypes;
import SceneBindings;
import PbrCommon;

struct TaaResolveBindings {
    SamplerState LinearClamp;
    Texture2D PreviousHistory;
    Texture2D PreviousNearness;
    Texture2D Depth;
    Texture2D Velocity;
    Texture2D CurrentHdr;
    Texture2D Reactive;
};
[[vk::binding(0, 3)]] ParameterBlock<TaaResolveBindings> Pass;

[[vk::push_constant]] ConstantBuffer<TaaPushConstants> Push;

float3 RgbToYCoCg(float3 C) {
    return float3(0.25 * C.r + 0.5 * C.g + 0.25 * C.b, 0.5 * C.r - 0.5 * C.b,
                  -0.25 * C.r + 0.5 * C.g - 0.25 * C.b);
}

float3 YCoCgToRgb(float3 Ycc) {
    float YMinusCg = Ycc.x - Ycc.z;
    return max(float3(YMinusCg + Ycc.y, Ycc.x + Ycc.z, YMinusCg - Ycc.y), float3(0.0, 0.0, 0.0));
}

static const int LanczosRadius = 3;

float Sinc(float X) {
    const float Angle = Pi * X;
    return abs(X) < 1e-4 ? 1.0 : sin(Angle) / Angle;
}

float LanczosWeight(float Distance) {
    return Sinc(Distance) * Sinc(Distance / float(LanczosRadius));
}

// The history is resampled again every frame, so the filter's loss compounds, and a sharp filter keeps more of a moving
// view. Its negative weights also draw dark and bright rims along edges, so the result stays within the 4x4 texels
// around the sample. Fewer texels would also cut off detail whose peak lies between them.
float3 SampleHistoryLanczos(float2 Uv) {
    const float2 SamplePosition = Uv / Push.InverseResolution - 0.5;
    const int2 Base = int2(floor(SamplePosition));
    const float2 Fraction = SamplePosition - float2(Base);
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    float2 Weights[2 * LanczosRadius];
    float2 WeightSum = float2(0.0, 0.0);
    for (int Tap = 0; Tap < 2 * LanczosRadius; ++Tap) {
        const float2 Distance = float(Tap - LanczosRadius + 1) - Fraction;
        Weights[Tap] = float2(LanczosWeight(Distance.x), LanczosWeight(Distance.y));
        WeightSum += Weights[Tap];
    }
    float3 Sum = float3(0.0, 0.0, 0.0);
    float3 Darkest = float3(1e30, 1e30, 1e30);
    float3 Brightest = float3(0.0, 0.0, 0.0);
    for (int Y = 0; Y < 2 * LanczosRadius; ++Y) {
        for (int X = 0; X < 2 * LanczosRadius; ++X) {
            const int2 Texel = clamp(Base + int2(X, Y) - LanczosRadius + 1, int2(0, 0), LastTexel);
            const float3 History =
                Pass.PreviousHistory.Load(int3(Texel, 0)).rgb;
            Sum += History * (Weights[X].x * Weights[Y].y);
            const bool AroundSample =
                X >= LanczosRadius - 2 && X <= LanczosRadius + 1 && Y >= LanczosRadius - 2 && Y <= LanczosRadius + 1;
            if (AroundSample) {
                Darkest = min(Darkest, History);
                Brightest = max(Brightest, History);
            }
        }
    }
    return clamp(Sum / (WeightSum.x * WeightSum.y), Darkest, Brightest);
}

float LoadDepth(int2 Pixel) {
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    return Pass.Depth
        .Load(int3(clamp(Pixel, int2(0, 0), LastTexel), 0))
        .r;
}

// An edge pixel is part object and part background, so it follows the nearest surface around it. Following its own
// surface instead leaves the object's outline behind on the background.
int2 FindNearestSurface(int2 Pixel) {
    int2 NearestTexel = Pixel;
    float NearestDepth = 1.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            const float Depth = LoadDepth(Pixel + int2(Dx, Dy));
            if (Depth < NearestDepth) {
                NearestDepth = Depth;
                NearestTexel = Pixel + int2(Dx, Dy);
            }
        }
    }
    return clamp(NearestTexel, int2(0, 0), int2(round(1.0 / Push.InverseResolution)) - 1);
}

// Whether the surface is a wire or bar a few pixels wide: what lies on both sides of it is farther away.
bool IsThinSurface(int2 Texel) {
    static const int2 Across[4] = {int2(3, 0), int2(0, 3), int2(2, 2), int2(2, -2)};
    static const float FartherRatio = 1.1;
    // Depth goes to 1 far away, and 1 - depth is nearly inversely proportional to the distance.
    const float NearestSide = (1.0 - LoadDepth(Texel)) / FartherRatio;
    for (int Direction = 0; Direction < 4; ++Direction) {
        const float FirstSide = 1.0 - LoadDepth(Texel + Across[Direction]);
        const float SecondSide = 1.0 - LoadDepth(Texel - Across[Direction]);
        if (max(FirstSide, SecondSide) < NearestSide) {
            return true;
        }
    }
    return false;
}

// Whether this frame's pixel is a wire about a pixel wide: along one axis both neighbors are farther away. Depth has no
// noise, so this also finds the wires of a mesh, which no line of bright pixels gives away.
bool IsThinWire(int2 Pixel) {
    static const int2 Across[2] = {int2(1, 0), int2(0, 1)};
    static const float FartherRatio = 1.015;
    const float NearestSide = (1.0 - LoadDepth(Pixel)) / FartherRatio;
    for (int Direction = 0; Direction < 2; ++Direction) {
        const float FirstSide = 1.0 - LoadDepth(Pixel + Across[Direction]);
        const float SecondSide = 1.0 - LoadDepth(Pixel - Across[Direction]);
        if (max(FirstSide, SecondSide) < NearestSide) {
            return true;
        }
    }
    return false;
}

float ToneLuminance(float3 Color) {
    const float Luminance = max(dot(Color, float3(0.2126, 0.7152, 0.0722)), 0.0);
    return Luminance / (1.0 + Luminance);
}

float LoadToneLuminance(Texture2D Picture, int2 Pixel) {
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    return ToneLuminance(Picture.Load(int3(clamp(Pixel, int2(0, 0), LastTexel), 0)).rgb);
}

// Of the tone luminance. In the dark, noise is many times as bright as what lies around it, but nobody sees it.
static const float SmallestVisible = 0.002;

static const int2 Ring[8] = {int2(1, 0),  int2(1, 1),   int2(0, 1),  int2(-1, 1),
                             int2(-1, 0), int2(-1, -1), int2(0, -1), int2(1, -1)};

// Whether this frame's pixel is on a line one or two pixels wide: it and the next pixels along the line are brighter
// than what lies on both sides. Where a slanted line steps aside, the next pixel along it is a diagonal one. Noise is
// as bright and as thin, but does not go on along a line.
bool IsThinHighlight(int2 Pixel) {
    static const float BrighterRatio = 1.25;
    float Near[8];
    float Far[8];
    for (int Index = 0; Index < 8; ++Index) {
        Near[Index] = LoadToneLuminance(Pass.CurrentHdr, Pixel + Ring[Index]);
        Far[Index] = LoadToneLuminance(Pass.CurrentHdr, Pixel + 2 * Ring[Index]);
    }
    const float Center = LoadToneLuminance(Pass.CurrentHdr, Pixel);
    for (int Along = 0; Along < 4; ++Along) {
        const float Ahead = max(Near[Along], max(Near[(Along + 7) % 8], Near[Along + 1]));
        const float Behind = max(Near[Along + 4], max(Near[Along + 3], Near[(Along + 5) % 8]));
        const int Left = Along + 2;
        const int Right = (Along + 6) % 8;
        const float Sides = min(max(Near[Left], Far[Right]), max(Far[Left], Near[Right]));
        if (min(Center, min(Ahead, Behind)) > Sides * BrighterRatio + SmallestVisible) {
            return true;
        }
    }
    return false;
}

float DarkestAround(Texture2D Picture, int2 Pixel) {
    float Darkest = 1.0;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            Darkest = min(Darkest, LoadToneLuminance(Picture, Pixel + int2(Dx, Dy)));
        }
    }
    return Darkest;
}

bool IsOtherBrightness(float Now, float Before) {
    static const float LargestRatio = 1.5;
    return max(Now, Before) > min(Now, Before) * LargestRatio + SmallestVisible;
}

// Whether the light on the surface changed. A line that this frame missed leaves the darker surface beside it as it
// was, and most of what lies two pixels away. A changed light changes both.
bool HasLightChanged(int2 Pixel, float2 PreviousUv) {
    static const int LargestCountBesideALine = 4;
    const int2 PreviousPixel = int2(PreviousUv / Push.InverseResolution);
    if (!IsOtherBrightness(DarkestAround(Pass.CurrentHdr, Pixel),
                           DarkestAround(Pass.PreviousHistory, PreviousPixel))) {
        return false;
    }
    int Changed = 0;
    for (int Index = 0; Index < 8; ++Index) {
        const int2 Beside = 2 * Ring[Index];
        Changed += IsOtherBrightness(LoadToneLuminance(Pass.CurrentHdr, Pixel + Beside),
                                     LoadToneLuminance(Pass.PreviousHistory, PreviousPixel + Beside))
            ? 1
            : 0;
    }
    return Changed > LargestCountBesideALine;
}

static const float LargestSharedMotionDifferencePixels = 0.5;

bool IsSameMotion(float2 Velocity, float2 Other) {
    return length((Other - Velocity) / Push.InverseResolution) <= LargestSharedMotionDifferencePixels;
}

// How something that stands still in the world and was seen here in the last frame moved over the picture.
float2 VelocityFromCamera(float2 PreviousUv, float Nearness) {
    const float3 Ndc = float3(PreviousUv.x * 2.0 - 1.0, 1.0 - PreviousUv.y * 2.0, 1.0 - Nearness);
    const float4 Clip = mul(Push.ClipFromPreviousClip, float4(Ndc, 1.0));
    return float2(Clip.x / Clip.w * 0.5 + 0.5, 0.5 - Clip.y / Clip.w * 0.5) - PreviousUv;
}

// Whether the history shows something nearer that has moved away from this surface since. A wire that moves along with
// the surface, but that this frame missed, has not.
bool IsUncovered(int2 Pixel, float2 PreviousUv, float2 Velocity) {
    static const float NearerRatio = 1.05;
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    const int2 PreviousPixel = int2(PreviousUv / Push.InverseResolution);
    const float HiddenBelow = (1.0 - LoadDepth(Pixel)) * NearerRatio;
    bool WasHidden = true;
    for (int Dy = -1; Dy <= 1; ++Dy) {
        for (int Dx = -1; Dx <= 1; ++Dx) {
            const int2 Texel = clamp(PreviousPixel + int2(Dx, Dy), int2(0, 0), LastTexel);
            const float Nearness = Pass.PreviousNearness.Load(int3(Texel, 0)).r;
            const bool IsNearer = Nearness > HiddenBelow;
            WasHidden = WasHidden && IsNearer;
            const float2 TexelUv = (float2(Texel) + 0.5) * Push.InverseResolution;
            if (IsNearer && !IsSameMotion(Velocity, VelocityFromCamera(TexelUv, Nearness))) {
                return true;
            }
        }
    }
    return WasHidden;
}

// Whether everything around the pixel moves with it, so its history belongs to the same surface.
bool MovesTogether(int2 Pixel, float2 Velocity) {
    const int2 LastTexel = int2(round(1.0 / Push.InverseResolution)) - 1;
    for (int Dy = -2; Dy <= 2; Dy += 2) {
        for (int Dx = -2; Dx <= 2; Dx += 2) {
            const float2 Other = Pass.Velocity
                                     .Load(int3(clamp(Pixel + int2(Dx, Dy), int2(0, 0), LastTexel), 0))
                                     .xy;
            if (!IsSameMotion(Velocity, Other)) {
                return false;
            }
        }
    }
    return true;
}

float4 Resolve(FullscreenOutput Input) {
    float4 CurrentRaw =
        Pass.CurrentHdr.SampleLevel(Pass.LinearClamp, Input.Uv, 0.0);
    float3 CurrentRgb = max(CurrentRaw.rgb, float3(0.0, 0.0, 0.0));
    if (any(isnan(CurrentRgb)) || any(isinf(CurrentRgb))) {
        CurrentRgb = float3(0.0, 0.0, 0.0);
    }

    if (Push.HistoryFrames == 0u) {
        return float4(CurrentRgb, 0.0);
    }

    const int2 NearestSurface = FindNearestSurface(int2(Input.Position.xy));
    float2 Velocity =
        Pass.Velocity.Load(int3(NearestSurface, 0)).xy;
    if (any(isnan(Velocity)) || any(isinf(Velocity))) {
        return float4(CurrentRgb, 0.0);
    }

    float2 PreviousUv = Input.Uv - Velocity;
    if (PreviousUv.x < 0.0 || PreviousUv.x > 1.0 || PreviousUv.y < 0.0 || PreviousUv.y > 1.0) {
        return float4(CurrentRgb, 0.0);
    }

    float3 M1 = float3(0.0, 0.0, 0.0);
    float3 M2 = float3(0.0, 0.0, 0.0);
    float WeightSum = 0.0;
    [unroll]
    for (int Dy = -1; Dy <= 1; ++Dy) {
        [unroll]
        for (int Dx = -1; Dx <= 1; ++Dx) {
            float2 SampleUv = Input.Uv + float2(float(Dx), float(Dy)) * Push.InverseResolution;
            float3 Neighbor = max(Pass.CurrentHdr
                                      .SampleLevel(Pass.LinearClamp, SampleUv, 0.0)
                                      .rgb,
                                  float3(0.0, 0.0, 0.0));
            if (any(isnan(Neighbor)) || any(isinf(Neighbor))) {
                Neighbor = CurrentRgb;
            }
            float3 Ycc = RgbToYCoCg(Neighbor);
            float W = 1.0 / (1.0 + max(Ycc.x, 0.0));
            M1 += Ycc * W;
            M2 += (Ycc * Ycc) * W;
            WeightSum += W;
        }
    }

    float InverseWeight = 1.0 / max(WeightSum, 1e-5);
    float3 Mean = M1 * InverseWeight;
    float3 StdDev = sqrt(max(M2 * InverseWeight - Mean * Mean, float3(0.0, 0.0, 0.0)));
    float3 BoxMin = Mean - StdDev * Push.HistoryClampScale;
    float3 BoxMax = Mean + StdDev * Push.HistoryClampScale;

    float3 HistoryRgb = SampleHistoryLanczos(PreviousUv);
    if (any(isnan(HistoryRgb)) || any(isinf(HistoryRgb))) {
        return float4(CurrentRgb, 0.0);
    }
    // The clamp drops a line that this frame happened to miss, so a line keeps its history for as many frames as the
    // jitter needs to hit it again. Between the wires of a mesh a miss looks like a light that went out, so the first
    // half of a wire's longer memory does not ask about the light.
    static const float LineMemoryFrames = 16.0;
    static const float HighlightMemory = 1.0;
    static const float WireMemory = 2.0;
    const int2 Pixel = int2(Input.Position.xy);
    const float Reactive = Push.HasReactive != 0u
        ? saturate(Pass.Reactive.SampleLevel(Pass.LinearClamp, Input.Uv, 0.0).r)
        : 0.0;
    // A flying spark is as thin and bright as a line, but the next frame misses it because it has moved on. Haze in
    // front of a line does not count.
    static const float FaintestParticle = 0.02;
    const bool HasParticle = Reactive > FaintestParticle;
    float LineMemory = 0.0;
    const bool AmongOtherMotion = !MovesTogether(Pixel, Velocity);
    if (!AmongOtherMotion && !IsUncovered(Pixel, PreviousUv, Velocity)) {
        const float Remembered = Pass.PreviousHistory
                                     .SampleLevel(Pass.LinearClamp, PreviousUv, 0.0)
                                     .a;
        LineMemory = IsThinWire(Pixel) ? WireMemory : max(Remembered - 1.0 / LineMemoryFrames, 0.0);
        if (LineMemory <= HighlightMemory) {
            LineMemory = HasLightChanged(Pixel, PreviousUv)  ? 0.0
                : !HasParticle && IsThinHighlight(Pixel) ? HighlightMemory
                                                         : LineMemory;
        }
    }
    float3 ClampedHistory =
        lerp(YCoCgToRgb(clamp(RgbToYCoCg(HistoryRgb), BoxMin, BoxMax)), HistoryRgb, saturate(LineMemory * 2.0));

    float WCurrent = 1.0 / (1.0 + max(dot(CurrentRgb, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float WHist = 1.0 / (1.0 + max(dot(ClampedHistory, float3(0.2126, 0.7152, 0.0722)), 0.0));
    float MotionLength = length(Velocity / max(Push.InverseResolution, float2(1e-5, 1e-5)));
    // A single frame hits only parts of a wire or line, so it needs more frames than a surface to look unbroken. A
    // young history is the mean of its frames, or its first one would show for long. A history that moves by parts of
    // a texel wears a line away, the more so the longer it is kept.
    const float MeanWeight = 1.0 / float(Push.HistoryFrames + 1u);
    const float SurfaceCurrentWeight = max(max(Push.CurrentWeight, 0.05), MeanWeight);
    static const float SettledThinWeight = 0.03;
    static const float WearingMotionPixels = 0.25;
    const float ThinWeight = max(SettledThinWeight, MeanWeight);
    const float Wear = saturate(MotionLength / WearingMotionPixels);
    const float StillWeight = IsThinSurface(NearestSurface) ? ThinWeight
        : LineMemory > 0.0                                  ? lerp(ThinWeight, SurfaceCurrentWeight, Wear)
                                                            : SurfaceCurrentWeight;
    // Leaves that pass in front of each other leave a trail, because a colorful surrounding hides that it is outdated.
    static const float OtherMotionCurrentWeight = 0.2;
    const float SurfaceWeight = AmongOtherMotion ? max(StillWeight, OtherMotionCurrentWeight) : StillWeight;
    float Alpha = min(SurfaceWeight + saturate(MotionLength * 0.05) * Push.MotionCurrentWeight, 0.5);
    float Blend = (Alpha * WCurrent) / max((1.0 - Alpha) * WHist + Alpha * WCurrent, 1e-5);
    Blend = lerp(Blend, 1.0, Reactive * Push.ReactiveCurrentWeight);
    float3 Resolved = lerp(ClampedHistory, CurrentRgb, Blend);
    return float4(Resolved, LineMemory);
}

struct TaaResolveOutput {
    float4 Picture : SV_Target0;
    // 1 - depth, which is nearly inversely proportional to the distance.
    float Nearness : SV_Target1;
};

[shader("fragment")]
TaaResolveOutput FragmentMain(FullscreenOutput Input) {
    TaaResolveOutput Output;
    Output.Picture = Resolve(Input);
    Output.Nearness = 1.0 - LoadDepth(int2(Input.Position.xy));
    return Output;
}
