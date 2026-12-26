import PbrCommon;

static const uint BeamMethodRaymarch = 0u;
static const uint BeamMethodAnalytic = 1u;
static const uint FogFlagXyJitter = 1u << 2u;

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(2, 0)]] SamplerCube BindlessCubemaps[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];
#include "FogVolume.slang"
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> FroxelWriteBuffers[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<VolumetricPushConstants> Push;

#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "SkyLight.slang"
#include "WeatherSurface.slang"
#include "ProbeGi.slang"

GpuSceneGlobals LoadGlobals() {
    return SceneGlobalsBuffers[NonUniformResourceIndex(Push.GlobalsBufferBindless)][0];
}

GpuFogParams LoadFogParams() {
    return FogParamsBuffers[NonUniformResourceIndex(Push.FogParamsBindless)][0];
}

float FogDensityAt(GpuFogParams Fog, float3 P) {
    float HeightTerm = Fog.HeightFog.x * exp(min(-(P.y - Fog.HeightFog.y) * Fog.HeightFog.z, 16.0));
    return max(Fog.AlbedoAndDensity.w + HeightTerm, 0.0);
}

// Loose snow, sand and spray that the wind drags along the ground: how much denser the air is there.
float DriftAlongGround(GpuSceneGlobals Globals, GpuFogParams Fog, float3 P, float3 Wrapped) {
    static const float LayerM = 0.3;
    static const float Densest = 7.0;
    const float LiftedShare = Fog.WeatherTravelM.w;
    const float HeightM = HeightAboveRainedOn(Globals, P);
    if (LiftedShare <= 0.0 || HeightM > 6.0 * LayerM) {
        return 0.0;
    }
    const float Streamers = smoothstep(0.35, 0.8, GroundNoise(Wrapped.xz, 2.0, 22u));
    return Densest * LiftedShare * Streamers * exp(-max(HeightM, 0.0) / LayerM);
}

// The density, and in y how thick a bank it lies in, 1 on average.
float2 WeatherDensityAt(GpuSceneGlobals Globals, GpuFogParams Fog, float3 P) {
    const float Density = Fog.WeatherAlbedoAndDensity.w;
    if (Density <= 0.0) {
        return float2(0.0, 1.0);
    }
    const float3 Wrapped = P + Globals.PatternOriginAndTime.xyz - Fog.WeatherTravelM.xyz;
    const float2 Across = Wrapped.xz + Wrapped.y * float2(0.35, 0.6);
    const float Banks = GroundNoise(Across, 8.0, 20u) * 0.65 + GroundNoise(Across + Wrapped.y, 4.0, 21u) * 0.35;
    // As much thicker inside a bank as the air between two banks is clear, so that the mean stays.
    const float Thickness = lerp(0.3, 1.7, smoothstep(0.3, 0.7, Banks));
    const float Drift = DriftAlongGround(Globals, Fog, P, Wrapped);
    return float2(Density * (Thickness + Drift) * SampleSkyOpenness(Globals, P, 0.8), Thickness);
}

// The froxels end at some distance. Behind it the weather goes on evenly, up to its ceiling.
float4 FadeIntoDistantWeather(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDirection, float NearM,
                              float FarM, float4 Volume) {
    const float Density = Fog.WeatherAlbedoAndDensity.w;
    if (Density <= 0.0) {
        return Volume;
    }
    const float CeilingM = Fog.WeatherCeilingM / max(RayDirection.y, 1e-3);
    const float Transmittance = exp(-Density * max(min(FarM, CeilingM) - NearM, 0.0));
    const float3 Glow = AverageSkyLight(Globals) * Fog.WeatherAlbedoAndDensity.rgb;
    return float4(Volume.rgb + Glow * ((1.0 - Transmittance) * Volume.a), Volume.a * Transmittance);
}

float PhaseHenyeyGreenstein(float CosTheta, float G) {
    float G2 = G * G;
    float Denom = max(1.0 + G2 - 2.0 * G * CosTheta, 1e-4);
    return (1.0 - G2) / (4.0 * Pi * Denom * sqrt(Denom));
}

float3 PixelViewDirection(GpuSceneGlobals Globals, float2 PixelPosition) {
    float2 Uv = PixelPosition * Globals.ViewportSizeAndInverse.zw;
    float2 Ndc = float2(Uv.x * 2.0 - 1.0, 1.0 - Uv.y * 2.0);
    float HalfFovSlopeY = Globals.CameraParams.z;
    float HalfFovSlopeX = HalfFovSlopeY * Globals.CameraParams.w;
    return float3(Ndc.x * HalfFovSlopeX, Ndc.y * HalfFovSlopeY, -1.0);
}

// Offset is the place inside the froxel, from 0 to 1.
float2 FroxelPixel(GpuFogParams Fog, GpuSceneGlobals Globals, uint2 Froxel, float2 Offset) {
    return min((float2(Froxel) + Offset) * float(Fog.TilePixels), Globals.ViewportSizeAndInverse.xy - 0.5);
}

float HaltonValue(uint Index, uint Base) {
    float Fraction = 1.0;
    float Result = 0.0;
    while (Index > 0u) {
        Fraction /= float(Base);
        Result += Fraction * float(Index % Base);
        Index /= Base;
    }
    return Result;
}

// The place inside the froxel where this frame samples it, from 0 to 1. Every froxel starts at another depth: a lamp is
// thinner than a slice, and if all froxels hit or missed it in the same frame, its glow would flicker and the
// neighborhood that limits the history would not hold the other frames.
float3 FroxelJitter(GpuFogParams Fog, uint3 Froxel) {
    if ((Fog.Flags & FogFlagXyJitter) == 0u) {
        return float3(0.5, 0.5, Fog.AmbientAndJitter.w);
    }
    uint Index = Fog.FrameIndex % 16u + 1u;
    float Start = InterleavedGradientNoise(float2(Froxel.xy), Froxel.z);
    return float3(HaltonValue(Index, 3u), HaltonValue(Index, 5u), frac(Start + Fog.AmbientAndJitter.w));
}

bool ReprojectFroxel(GpuSceneGlobals Globals, GpuFogParams Fog, float3 P, out float3 PreviousCoordinate) {
    PreviousCoordinate = float3(0.0, 0.0, 0.0);
    float4 PreviousClip = mul(Fog.PreviousViewProjFromCurrent, float4(P, 1.0));
    if (PreviousClip.w <= 1e-4) {
        return false;
    }
    float2 PreviousNdc = PreviousClip.xy / PreviousClip.w;
    float2 PreviousUv = float2(PreviousNdc.x * 0.5 + 0.5, 0.5 - PreviousNdc.y * 0.5);
    if (any(PreviousUv < 0.0) || any(PreviousUv > 1.0)) {
        return false;
    }
    float2 PreviousPixel = PreviousUv * Globals.ViewportSizeAndInverse.xy;
    PreviousCoordinate = float3(PreviousPixel / float(Fog.TilePixels), DepthToSlice(Fog, PreviousClip.w));
    return PreviousCoordinate.z <= float(Fog.GridZ);
}

// The light of the sky that reaches the fog from all around, on average, where no probes know better.
float3 SkyLightInFog(GpuSceneGlobals Globals, GpuFogParams Fog) {
    if (Globals.SkyTableBindless == 0xFFFFFFFFu) {
        return Fog.AmbientAndJitter.rgb;
    }
    return AverageSkyLight(Globals);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void InjectFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY || Id.z >= Fog.GridZ) {
        return;
    }
    GpuSceneGlobals Globals = LoadGlobals();

    float3 Jitter = FroxelJitter(Fog, Id);
    float2 PixelPosition = FroxelPixel(Fog, Globals, Id.xy, Jitter.xy);
    float Depth = SliceToDepth(Fog, float(Id.z) + Jitter.z);
    // Not from the place of the sample, which can lie at the camera itself.
    float3 RayDirection;
    float Distance;
    PixelRay(Globals, Fog, PixelPosition, Depth, RayDirection, Distance);
    float3 P = RayDirection * Distance;
    float G = Fog.HeightFog.w;

    float Density = FogDensityAt(Fog, P);
    const GiLightInAir Air = SampleGiLightInAir(Globals, P);
    float3 DirectLight = float3(0.0, 0.0, 0.0);

    float3 SunL = normalize(Globals.DirectionToSunAndIntensity.xyz);
    float SunScale = Fog.LightScales.x * Globals.DirectionToSunAndIntensity.w;
    if (SunScale > 0.0) {
        float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunScale;
        DirectLight +=
            SunRadiance * PhaseHenyeyGreenstein(dot(SunL, RayDirection), G) * SampleSunShadowAtPoint(Globals, P);
    }

    if (Globals.LocalLightCount > 0u && Fog.LightScales.y > 0.0) {
        uint Cluster = ComputeLocalLightCluster(Globals, PixelPosition, Depth);
        uint OffsetSlot = Cluster * 2u;
        uint Offset = ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot];
        uint Count = ClusterUintBuffers[NonUniformResourceIndex(Globals.ClusterGridBindless)][OffsetSlot + 1u];
        for (uint Item = 0u; Item < Count; ++Item) {
            GpuLocalLight Light = LoadLocalLight(Globals, LoadClusterLightIndex(Globals, Offset + Item));
            if (Light.RadianceAndType.w == LocalLightSpotBeam || Light.SpotParams.z <= 0.0) {
                continue;
            }
            float3 L;
            float3 Radiance;
            if (!EvaluateLocalLight(Light, P, L, Radiance)) {
                continue;
            }
            Radiance *= Light.SpotParams.z * Fog.LightScales.y * SampleLocalShadowAtPoint(Globals, Light, P);
            DirectLight += Radiance * PhaseHenyeyGreenstein(dot(L, RayDirection), G);
        }
    }

    const float3 FogLight = DirectLight + Air.Light + SkyLightInFog(Globals, Fog) * Air.OutsideShare;
    float4 Current = float4(FogLight * Fog.AlbedoAndDensity.rgb * Density, Density);
    const float2 Weather = WeatherDensityAt(Globals, Fog, P);
    if (Weather.x > 0.0) {
        // Little light from around comes into the middle of a bank.
        const float3 FromAround =
            (Air.Light + AverageSkyLight(Globals) * Air.OutsideShare) * lerp(1.25, 0.8, 0.5 * Weather.y);
        Current += float4((DirectLight + FromAround) * Fog.WeatherAlbedoAndDensity.rgb, 1.0) * Weather.x;
    }
    if (!all(isfinite(Current))) {
        Current = float4(0.0, 0.0, 0.0, 0.0);
    }

    FroxelWriteBuffers[NonUniformResourceIndex(Push.RawBindless)][FroxelIndex(Fog, Id.x, Id.y, Id.z)] = Current;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void TemporalFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY || Id.z >= Fog.GridZ) {
        return;
    }
    uint Index = FroxelIndex(Fog, Id.x, Id.y, Id.z);
    float4 Current = FroxelReadBuffers[NonUniformResourceIndex(Push.RawBindless)][Index];

    float Blend = Fog.LightScales.z;
    if (Fog.LightScales.w > 0.5 && Blend > 0.0) {
        GpuSceneGlobals Globals = LoadGlobals();
        float2 PixelPosition = FroxelPixel(Fog, Globals, Id.xy, float2(0.5, 0.5));
        float Depth = SliceToDepth(Fog, float(Id.z) + 0.5);
        float3 ViewPosition = PixelViewDirection(Globals, PixelPosition) * Depth;
        float3 P = mul(Fog.ViewToCameraRelative, float4(ViewPosition, 1.0)).xyz;
        float3 PreviousCoordinate;
        if (ReprojectFroxel(Globals, Fog, P, PreviousCoordinate)) {
            float4 History = SampleFroxels(Fog, Push.ScatterPreviousBindless, PreviousCoordinate);
            if (all(isfinite(History))) {
                int3 Max = int3(int(Fog.GridX) - 1, int(Fog.GridY) - 1, int(Fog.GridZ) - 1);
                float4 Sum = Current;
                float4 SumSquared = Current * Current;
                float4 Low = Current;
                float4 High = Current;
                [unroll]
                for (uint Tap = 0u; Tap < 6u; ++Tap) {
                    int3 Offset = int3(0, 0, 0);
                    Offset[Tap >> 1u] = ((Tap & 1u) != 0u) ? 1 : -1;
                    int3 C = clamp(int3(Id) + Offset, int3(0, 0, 0), Max);
                    float4 V = FroxelReadBuffers[NonUniformResourceIndex(Push.RawBindless)]
                                                [FroxelIndex(Fog, uint(C.x), uint(C.y), uint(C.z))];
                    Sum += V;
                    SumSquared += V * V;
                    Low = min(Low, V);
                    High = max(High, V);
                }
                float4 Mean = Sum / 7.0;
                float4 Sigma = sqrt(max(SumSquared / 7.0 - Mean * Mean, float4(0.0, 0.0, 0.0, 0.0)));
                float4 BoxLow = max(Low, Mean - Sigma * Fog.HistoryClampScale);
                float4 BoxHigh = min(High, Mean + Sigma * Fog.HistoryClampScale);
                Current = lerp(Current, clamp(History, BoxLow, BoxHigh), Blend);
            }
        }
    }
    FroxelWriteBuffers[NonUniformResourceIndex(Push.ScatterCurrentBindless)][Index] = Current;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void IntegrateFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY) {
        return;
    }
    GpuSceneGlobals Globals = LoadGlobals();
    float DistancePerDepth = length(PixelViewDirection(Globals, FroxelPixel(Fog, Globals, Id.xy, float2(0.5, 0.5))));
    float3 Accumulated = float3(0.0, 0.0, 0.0);
    float Transmittance = 1.0;
    float PreviousDepth = SliceToDepth(Fog, 0.0);
    for (uint Z = 0u; Z < Fog.GridZ; ++Z) {
        uint Index = FroxelIndex(Fog, Id.x, Id.y, Z);
        float4 Value = FroxelReadBuffers[NonUniformResourceIndex(Push.ScatterCurrentBindless)][Index];
        float NextDepth = SliceToDepth(Fog, float(Z + 1u));
        float Thickness = (NextDepth - PreviousDepth) * DistancePerDepth;
        PreviousDepth = NextDepth;
        float Sigma = max(Value.w, 1e-6);
        float SliceT = exp(-Sigma * Thickness);
        float3 Scatter = (Value.rgb - Value.rgb * SliceT) / Sigma;
        Accumulated += Transmittance * Scatter;
        Transmittance *= SliceT;
        FroxelWriteBuffers[NonUniformResourceIndex(Push.IntegratedBindless)][Index] =
            float4(Accumulated, Transmittance);
    }
}

struct FullscreenOutput {
    float4 Position : SV_Position;
    [[vk::location(0)]] float2 Uv : TEXCOORD0;
};

[shader("vertex")]
FullscreenOutput ApplyVertex(uint VertexId : SV_VertexID) {
    FullscreenOutput Out;
    Out.Uv = float2((VertexId << 1u) & 2u, VertexId & 2u);
    Out.Position = float4(Out.Uv * 2.0 - 1.0, 0.0, 1.0);
    return Out;
}

float InterleavedGradientNoise(float2 Pixel, uint Frame) {
    float2 P = Pixel + 5.588238 * float(Frame % 64u);
    return frac(52.9829189 * frac(dot(P, float2(0.06711056, 0.00583715))));
}

float BeamShadowDither(float2 Pixel, uint Frame) {
    uint2 P = uint2(Pixel);
    uint State = P.x * 747796405u + P.y * 2891336453u + 2246822519u;
    uint Word = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    Word = (Word >> 22u) ^ Word;
    return frac(float(Word) * (1.0 / 4294967296.0) + 0.6180339887 * float(Frame % 64u));
}

float3 MarchSpotBeam(GpuSceneGlobals Globals, GpuFogParams Fog, GpuLocalLight Light, float3 RayDirection, float MaxT,
                     uint Steps, float Noise) {
    float3 Center = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float B = dot(Center, RayDirection);
    float C = dot(Center, Center) - Range * Range;
    float Disc = B * B - C;
    if (Disc <= 0.0) {
        return float3(0.0, 0.0, 0.0);
    }
    float SqrtDiscriminant = sqrt(Disc);
    float T0 = max(B - SqrtDiscriminant, Fog.DepthParams.x);
    float T1 = min(B + SqrtDiscriminant, MaxT);
    if (T1 <= T0) {
        return float3(0.0, 0.0, 0.0);
    }
    Steps = max(Steps, 1u);
    float StepLength = (T1 - T0) / float(Steps);
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Step = 0u; Step < Steps; ++Step) {
        float T = T0 + (float(Step) + Noise) * StepLength;
        float3 P = RayDirection * T;
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float Density = FogDensityAt(Fog, P);
        float Shadow = SampleLocalShadowAtPoint(Globals, Light, P);
        Sum +=
            Radiance * (Density * Shadow * exp(-Density * T)
                        * PhaseHenyeyGreenstein(dot(L, RayDirection), Fog.HeightFog.w));
    }
    return Sum * (StepLength * Light.SpotParams.z * Fog.LightScales.y) * Fog.AlbedoAndDensity.rgb;
}

float ViewDepthOf(GpuSceneGlobals Globals, float DeviceDepth) {
    const float Near = Globals.CameraParams.x;
    const float Far = Globals.CameraParams.y;
    return (Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6);
}

void PixelRay(GpuSceneGlobals Globals, GpuFogParams Fog, float2 PixelPosition, float ViewDepth, out float3 RayDirection,
              out float MaxT) {
    float3 ViewDirection = PixelViewDirection(Globals, PixelPosition);
    MaxT = ViewDepth * length(ViewDirection);
    RayDirection = normalize(mul(Fog.ViewToCameraRelative, float4(ViewDirection, 0.0)).xyz);
}

float3 MarchAllBeams(
    GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDirection, float MaxT, uint Steps, float Noise) {
    float3 Scatter = float3(0.0, 0.0, 0.0);
    for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
        uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
        if (LightIndex >= Globals.LocalLightCount) {
            continue;
        }
        Scatter += MarchSpotBeam(Globals, Fog, LoadLocalLight(Globals, LightIndex), RayDirection, MaxT, Steps, Noise);
    }
    return Scatter;
}

bool SpotConeChord(GpuLocalLight Light, float3 Direction, out float T0, out float T1) {
    T0 = 0.0;
    T1 = 0.0;
    float3 Apex = Light.PositionAndRange.xyz;
    float Range = Light.PositionAndRange.w;
    float3 Axis = normalize(Light.DirectionAndCosOuter.xyz);
    float CosOuter = clamp(Light.DirectionAndCosOuter.w, 0.05, 0.9999);
    float Cos2 = CosOuter * CosOuter;
    float3 Co = -Apex;
    float Dv = dot(Direction, Axis);
    float Cov = dot(Co, Axis);
    float Low = -1e30;
    float High = 1e30;
    if (abs(Dv) > 1e-6) {
        float Ta = -Cov / Dv;
        float Tb = (Range - Cov) / Dv;
        Low = min(Ta, Tb);
        High = max(Ta, Tb);
    } else if (Cov < 0.0 || Cov > Range) {
        return false;
    }
    float Qa = Dv * Dv - Cos2;
    float Qb = 2.0 * (Dv * Cov - dot(Direction, Co) * Cos2);
    float Qc = Cov * Cov - dot(Co, Co) * Cos2;
    if (abs(Qa) < 1e-6) {
        if (abs(Qb) < 1e-8) {
            if (Qc < 0.0) {
                return false;
            }
        } else if (Qb > 0.0) {
            Low = max(Low, -Qc / Qb);
        } else {
            High = min(High, -Qc / Qb);
        }
    } else {
        float Disc = Qb * Qb - 4.0 * Qa * Qc;
        if (Disc < 0.0) {
            if (Qa < 0.0) {
                return false;
            }
        } else {
            float SqrtDiscriminant = sqrt(Disc);
            float R0 = (-Qb - SqrtDiscriminant) / (2.0 * Qa);
            float R1 = (-Qb + SqrtDiscriminant) / (2.0 * Qa);
            float RLow = min(R0, R1);
            float RHigh = max(R0, R1);
            if (Qa < 0.0) {
                Low = max(Low, RLow);
                High = min(High, RHigh);
            } else if (min(High, RLow) - Low >= High - max(Low, RHigh)) {
                High = min(High, RLow);
            } else {
                Low = max(Low, RHigh);
            }
        }
    }
    T0 = Low;
    T1 = High;
    return T1 > T0;
}

float InverseSquareIntegral(float3 Direction, float3 Apex, float Ta, float Tb) {
    float Tc = dot(Direction, Apex);
    float H = max(sqrt(max(dot(Apex, Apex) - Tc * Tc, 0.0)), 0.02);
    return (atan((Tb - Tc) / H) - atan((Ta - Tc) / H)) / H;
}

float3 ChordSpotBeam(GpuSceneGlobals Globals, GpuFogParams Fog, GpuLocalLight Light, float3 RayDirection, float T0,
                     float T1, uint Segments, bool UseShadow, float Noise) {
    float3 Apex = Light.PositionAndRange.xyz;
    float StepLength = (T1 - T0) / float(Segments);
    float3 Sum = float3(0.0, 0.0, 0.0);
    for (uint Segment = 0u; Segment < Segments; ++Segment) {
        float Ta = T0 + float(Segment) * StepLength;
        float Tm = Ta + StepLength * 0.5;
        float3 P = RayDirection * Tm;
        float3 L;
        float3 Radiance;
        if (!EvaluateLocalLight(Light, P, L, Radiance)) {
            continue;
        }
        float3 ToLight = Apex - P;
        float3 Unattenuated = Radiance * max(dot(ToLight, ToLight), 0.01);
        float Density = FogDensityAt(Fog, P);
        float Shadow = 1.0;
        if (UseShadow) {
            float Offset = frac(Noise + 0.6180339887 * float(Segment));
            Shadow = 0.0;
            for (uint Tap = 0u; Tap < Fog.BeamShadowTaps; ++Tap) {
                float Ts = Ta + StepLength * ((float(Tap) + Offset) / float(Fog.BeamShadowTaps));
                Shadow += SampleLocalShadowAtPoint(Globals, Light, RayDirection * Ts);
            }
            Shadow /= float(Fog.BeamShadowTaps);
        }
        float Weight =
            Density * Shadow * exp(-Density * Tm) * PhaseHenyeyGreenstein(dot(L, RayDirection), Fog.HeightFog.w);
        Sum += Unattenuated * (Weight * InverseSquareIntegral(RayDirection, Apex, Ta, Ta + StepLength));
    }
    return Sum * (Light.SpotParams.z * Fog.LightScales.y) * Fog.AlbedoAndDensity.rgb;
}

float3 AnalyticAllBeams(GpuSceneGlobals Globals, GpuFogParams Fog, float3 RayDirection, float MaxT, float Noise) {
    float3 Scatter = float3(0.0, 0.0, 0.0);
    for (uint Beam = 0u; Beam < Fog.BeamCount; ++Beam) {
        uint LightIndex = Fog.BeamLightIndices[Beam >> 2u][Beam & 3u];
        if (LightIndex >= Globals.LocalLightCount) {
            continue;
        }
        GpuLocalLight Light = LoadLocalLight(Globals, LightIndex);
        float T0;
        float T1;
        if (!SpotConeChord(Light, RayDirection, T0, T1)) {
            continue;
        }
        T0 = max(T0, Fog.DepthParams.x);
        T1 = min(T1, MaxT);
        if (T1 > T0) {
            if (Light.SpotParams.w >= 0.0 && Globals.LocalShadowCount > 0u) {
                Scatter +=
                    ChordSpotBeam(Globals, Fog, Light, RayDirection, T0, T1, Fog.BeamShadowSegments, true, Noise);
            } else {
                Scatter += ChordSpotBeam(Globals, Fog, Light, RayDirection, T0, T1, 3u, false, 0.5);
            }
        }
    }
    return Scatter;
}

float4 FogAndBeamsInFrontOf(GpuSceneGlobals Globals, float2 PixelPosition, float SurfaceDepth) {
    const GpuFogParams Fog = LoadFogParams();
    const float ViewDepth = min(SurfaceDepth, Fog.DepthParams.y);
    float4 Volume = FogInFrontOf(Fog, Push.IntegratedBindless, PixelPosition, ViewDepth);
    if (SurfaceDepth > ViewDepth) {
        float3 Direction;
        float VolumeEndM;
        PixelRay(Globals, Fog, PixelPosition, ViewDepth, Direction, VolumeEndM);
        Volume = FadeIntoDistantWeather(Globals, Fog, Direction, VolumeEndM, VolumeEndM * (SurfaceDepth / ViewDepth),
                                        Volume);
    }
    float3 Scatter = max(Volume.rgb, float3(0.0, 0.0, 0.0));
    if (Fog.BeamCount > 0u && Globals.LocalLightCount > 0u) {
        float3 RayDirection;
        float MaxT;
        PixelRay(Globals, Fog, PixelPosition, ViewDepth, RayDirection, MaxT);
        if ((Fog.Flags & 3u) == BeamMethodAnalytic) {
            Scatter +=
                AnalyticAllBeams(Globals, Fog, RayDirection, MaxT, BeamShadowDither(PixelPosition, Fog.FrameIndex));
        } else {
            Scatter += MarchAllBeams(Globals, Fog, RayDirection, MaxT, Fog.BeamSteps,
                                     InterleavedGradientNoise(PixelPosition, Fog.FrameIndex));
        }
    }
    if (any(isnan(Scatter)) || any(isinf(Scatter))) {
        Scatter = float3(0.0, 0.0, 0.0);
    }
    return float4(Scatter, saturate(Volume.a));
}

[shader("fragment")]
float4 ApplyFragment(FullscreenOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = LoadGlobals();
    const float2 PixelPosition = Input.Position.xy;
    const float DeviceDepth =
        BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Input.Uv, 0.0).r;
    const float ViewDepth = ViewDepthOf(Globals, DeviceDepth);

    float4 Volume = float4(0.0, 0.0, 0.0, 1.0);
    if (Globals.FogParamsBindless != 0xFFFFFFFFu) {
        Volume = FogAndBeamsInFrontOf(Globals, PixelPosition, ViewDepth);
    }
    // The picture of the sky already holds all of its air.
    if (DeviceDepth < 1.0) {
        Volume = FogBeforeAir(Volume, AirInFrontOf(Globals, PixelPosition, ViewDepth));
    }
    return Volume;
}
