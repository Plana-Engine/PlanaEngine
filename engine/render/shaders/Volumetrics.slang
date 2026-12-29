import Fullscreen;
import PbrCommon;
import SceneBindings;

#include "FogVolume.slang"

struct VolumetricsBindings {
    SamplerState NearestClamp;
    StructuredBuffer<GpuFogParams> FogParams;
    RWStructuredBuffer<float4> Raw;
    RWStructuredBuffer<float4> ScatterCurrent;
    RWStructuredBuffer<float4> Integrated;
    Texture2D Depth;
    StructuredBuffer<float4> ScatterPrevious;
};
[[vk::binding(0, 3)]] ParameterBlock<VolumetricsBindings> Pass;

#include "LocalLighting.slang"
#include "PointShadows.slang"
#include "SkyLight.slang"
#include "WeatherSurface.slang"
#include "ProbeGi.slang"
#include "FogBeforeSurface.slang"

GpuSceneGlobals LoadGlobals() {
    return Scene.Globals[0];
}

GpuFogParams LoadFogParams() {
    return Pass.FogParams[0];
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
    if (Globals.HasSkyTable == 0u) {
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
        uint Offset = Scene.ClusterGrid[OffsetSlot];
        uint Count = Scene.ClusterGrid[OffsetSlot + 1u];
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

    Pass.Raw[FroxelIndex(Fog, Id.x, Id.y, Id.z)] = Current;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void TemporalFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY || Id.z >= Fog.GridZ) {
        return;
    }
    uint Index = FroxelIndex(Fog, Id.x, Id.y, Id.z);
    float4 Current = Pass.Raw[Index];

    float Blend = Fog.LightScales.z;
    if (Fog.LightScales.w > 0.5 && Blend > 0.0) {
        GpuSceneGlobals Globals = LoadGlobals();
        float2 PixelPosition = FroxelPixel(Fog, Globals, Id.xy, float2(0.5, 0.5));
        float Depth = SliceToDepth(Fog, float(Id.z) + 0.5);
        float3 ViewPosition = PixelViewDirection(Globals, PixelPosition) * Depth;
        float3 P = mul(Fog.ViewToCameraRelative, float4(ViewPosition, 1.0)).xyz;
        float3 PreviousCoordinate;
        if (ReprojectFroxel(Globals, Fog, P, PreviousCoordinate)) {
            float4 History = SampleFroxels(Fog, Pass.ScatterPrevious, PreviousCoordinate);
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
                    float4 V = Pass.Raw[FroxelIndex(Fog, uint(C.x), uint(C.y), uint(C.z))];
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
    Pass.ScatterCurrent[Index] = Current;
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
        float4 Value = Pass.ScatterCurrent[Index];
        float NextDepth = SliceToDepth(Fog, float(Z + 1u));
        float Thickness = (NextDepth - PreviousDepth) * DistancePerDepth;
        PreviousDepth = NextDepth;
        float Sigma = max(Value.w, 1e-6);
        float SliceT = exp(-Sigma * Thickness);
        float3 Scatter = (Value.rgb - Value.rgb * SliceT) / Sigma;
        Accumulated += Transmittance * Scatter;
        Transmittance *= SliceT;
        Pass.Integrated[Index] = float4(Accumulated, Transmittance);
    }
}

[shader("fragment")]
float4 ApplyFragment(FullscreenOutput Input) : SV_Target0 {
    const GpuSceneGlobals Globals = LoadGlobals();
    const float2 PixelPosition = Input.Position.xy;
    const float DeviceDepth =
        Pass.Depth.SampleLevel(Pass.NearestClamp, Input.Uv, 0.0).r;
    const float ViewDepth = LinearizeSceneDepth(Globals, DeviceDepth);

    float4 Volume = float4(0.0, 0.0, 0.0, 1.0);
    if (Globals.HasFogParams != 0u) {
        Volume = FogAndBeamsInFrontOf(Globals, LoadFogParams(), PixelPosition, ViewDepth);
    }
    // The picture of the sky already holds all of its air.
    if (DeviceDepth < 1.0) {
        Volume = FogBeforeAir(Volume, AirInFrontOf(Globals, PixelPosition, ViewDepth));
    }
    return Volume;
}
