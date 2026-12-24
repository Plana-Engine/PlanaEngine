import PbrCommon;

static const uint BeamMethodRaymarch = 0u;
static const uint BeamMethodAnalytic = 1u;
static const uint FogFlagXyJitter = 1u << 2u;
static const uint TileGroupSize = 8u;
static const uint TileGroupSizeWithBorder = TileGroupSize + 2u;
static const float4 HiddenFroxel = float4(0.0, 0.0, 0.0, -1.0);

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuSceneGlobals> SceneGlobalsBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalLight> LocalLightBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> ClusterUintBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<GpuLocalShadow> LocalShadowBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<float4> FroxelReadBuffers[];
[[vk::binding(1, 0)]] StructuredBuffer<uint> SliceCountBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> SliceCountWriteBuffers[];
#include "FogVolume.slang"
[[vk::binding(1, 0)]] StructuredBuffer<GpuFogParams> FogParamsBuffers[];
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> FroxelWriteBuffers[];
[[vk::binding(3, 0)]] Sampler2DArrayShadow BindlessShadowArrays[];

[[vk::push_constant]] ConstantBuffer<VolumetricPushConstants> Push;

#include "LocalLighting.slang"
#include "PointShadows.slang"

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

float2 FroxelJitterXy(GpuFogParams Fog) {
    if ((Fog.Flags & FogFlagXyJitter) == 0u) {
        return float2(0.5, 0.5);
    }
    uint Index = Fog.FrameIndex % 16u + 1u;
    return float2(HaltonValue(Index, 3u), HaltonValue(Index, 5u));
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

float LinearViewDepth(GpuSceneGlobals Globals, GpuFogParams Fog, float DeviceDepth) {
    float Near = Globals.CameraParams.x;
    float Far = Globals.CameraParams.y;
    return min((Near * Far) / max(Far - DeviceDepth * (Far - Near), 1e-6), Fog.DepthParams.y);
}

groupshared float FarthestDeviceDepth[TileGroupSizeWithBorder * TileGroupSizeWithBorder];

// The slices of each tile that a pixel of the tile or of its neighbors can read; everything behind them is hidden.
[shader("compute")]
[numthreads(TileGroupSizeWithBorder, TileGroupSizeWithBorder, 1)]
void CountVisibleSlices(uint3 Group : SV_GroupID, uint3 Local : SV_GroupThreadID) {
    GpuFogParams Fog = LoadFogParams();
    GpuSceneGlobals Globals = LoadGlobals();
    const int2 Last = int2(int(Fog.GridX), int(Fog.GridY)) - 1;
    const uint2 Tile = uint2(clamp(int2(Group.xy * TileGroupSize + Local.xy) - 1, int2(0, 0), Last));
    float Farthest = 0.0;
    for (uint Y = 1u; Y < Fog.TilePixels; Y += 2u) {
        for (uint X = 1u; X < Fog.TilePixels; X += 2u) {
            const float2 Uv = float2(Tile * Fog.TilePixels + uint2(X, Y)) * Globals.ViewportSizeAndInverse.zw;
            const float4 Depths = BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].GatherRed(Uv);
            Farthest = max(Farthest, max(max(Depths.x, Depths.y), max(Depths.z, Depths.w)));
        }
    }
    const uint Index = Local.y * TileGroupSizeWithBorder + Local.x;
    FarthestDeviceDepth[Index] = Farthest;
    GroupMemoryBarrierWithGroupSync();

    const uint2 Output = Group.xy * TileGroupSize + Local.xy;
    if (any(Local.xy >= TileGroupSize) || Output.x >= Fog.GridX || Output.y >= Fog.GridY) {
        return;
    }
    for (uint Neighbor = 0u; Neighbor < 9u; ++Neighbor) {
        Farthest = max(Farthest, FarthestDeviceDepth[Index + (Neighbor / 3u) * TileGroupSizeWithBorder + Neighbor % 3u]);
    }
    const uint Slices = uint(DepthToSlice(Fog, LinearViewDepth(Globals, Fog, Farthest))) + 1u;
    SliceCountWriteBuffers[NonUniformResourceIndex(Push.VisibleSlicesBindless)][Output.y * Fog.GridX + Output.x] =
        min(Slices, Fog.GridZ);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void InjectFroxels(uint3 Id : SV_DispatchThreadID) {
    GpuFogParams Fog = LoadFogParams();
    if (Id.x >= Fog.GridX || Id.y >= Fog.GridY || Id.z >= Fog.GridZ) {
        return;
    }
    const uint Index = FroxelIndex(Fog, Id.x, Id.y, Id.z);
    if (Id.z >= SliceCountBuffers[NonUniformResourceIndex(Push.VisibleSlicesBindless)][Id.y * Fog.GridX + Id.x]) {
        FroxelWriteBuffers[NonUniformResourceIndex(Push.RawBindless)][Index] = HiddenFroxel;
        return;
    }
    GpuSceneGlobals Globals = LoadGlobals();

    float2 PixelPosition =
        min((float2(Id.xy) + FroxelJitterXy(Fog)) * float(Fog.TilePixels), Globals.ViewportSizeAndInverse.xy - 0.5);
    float Depth = SliceToDepth(Fog, float(Id.z) + Fog.AmbientAndJitter.w);
    float3 ViewPosition = PixelViewDirection(Globals, PixelPosition) * Depth;
    float3 P = mul(Fog.ViewToCameraRelative, float4(ViewPosition, 1.0)).xyz;
    float3 RayDirection = normalize(P);
    float G = Fog.HeightFog.w;

    float Density = FogDensityAt(Fog, P);
    float3 Lighting = Fog.AmbientAndJitter.rgb;

    float3 SunL = normalize(Globals.SunDirectionAndIntensity.xyz);
    float SunScale = Fog.LightScales.x * Globals.SunDirectionAndIntensity.w;
    if (SunScale > 0.0) {
        float3 SunRadiance = Globals.SunColorAndIblIntensity.rgb * SunScale;
        Lighting +=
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
            Lighting += Radiance * PhaseHenyeyGreenstein(dot(L, RayDirection), G);
        }
    }

    float4 Current = float4(Lighting * Fog.AlbedoAndDensity.rgb * Density, Density);
    if (!all(isfinite(Current))) {
        Current = float4(0.0, 0.0, 0.0, 0.0);
    }

    FroxelWriteBuffers[NonUniformResourceIndex(Push.RawBindless)][Index] = Current;
}

bool SampleHistory(GpuFogParams Fog, float3 Coordinate, out float4 History) {
    const int3 Last = int3(int(Fog.GridX), int(Fog.GridY), int(Fog.GridZ)) - 1;
    const float3 C = clamp(Coordinate - 0.5, float3(0.0, 0.0, 0.0), float3(Last));
    const float3 F = frac(C);
    float4 Sum = float4(0.0, 0.0, 0.0, 0.0);
    float Weight = 0.0;
    [unroll]
    for (uint Corner = 0u; Corner < 8u; ++Corner) {
        const int3 Bits = int3(int(Corner & 1u), int((Corner >> 1u) & 1u), int(Corner >> 2u));
        const uint3 I = uint3(min(int3(C) + Bits, Last));
        const float4 Value = FroxelReadBuffers[NonUniformResourceIndex(Push.ScatterPreviousBindless)]
                                              [FroxelIndex(Fog, I.x, I.y, I.z)];
        const float3 W = lerp(1.0 - F, F, float3(Bits));
        const float CornerWeight = Value.a < 0.0 ? 0.0 : W.x * W.y * W.z;
        Sum += Value * CornerWeight;
        Weight += CornerWeight;
    }
    History = Sum / max(Weight, 1e-4);
    return Weight > 1e-4 && all(isfinite(History));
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
    if (Current.a >= 0.0 && Fog.LightScales.w > 0.5 && Blend > 0.0) {
        GpuSceneGlobals Globals = LoadGlobals();
        float2 PixelPosition =
            min((float2(Id.xy) + 0.5) * float(Fog.TilePixels), Globals.ViewportSizeAndInverse.xy - 0.5);
        float Depth = SliceToDepth(Fog, float(Id.z) + 0.5);
        float3 ViewPosition = PixelViewDirection(Globals, PixelPosition) * Depth;
        float3 P = mul(Fog.ViewToCameraRelative, float4(ViewPosition, 1.0)).xyz;
        float3 PreviousCoordinate;
        if (ReprojectFroxel(Globals, Fog, P, PreviousCoordinate)) {
            float4 History;
            if (SampleHistory(Fog, PreviousCoordinate, History)) {
                int3 Max = int3(int(Fog.GridX) - 1, int(Fog.GridY) - 1, int(Fog.GridZ) - 1);
                float4 Sum = Current;
                float4 SumSquared = Current * Current;
                float4 Low = Current;
                float4 High = Current;
                float Count = 1.0;
                [unroll]
                for (uint Tap = 0u; Tap < 6u; ++Tap) {
                    int3 Offset = int3(0, 0, 0);
                    Offset[Tap >> 1u] = ((Tap & 1u) != 0u) ? 1 : -1;
                    int3 C = clamp(int3(Id) + Offset, int3(0, 0, 0), Max);
                    float4 V = FroxelReadBuffers[NonUniformResourceIndex(Push.RawBindless)]
                                                [FroxelIndex(Fog, uint(C.x), uint(C.y), uint(C.z))];
                    if (V.a < 0.0) {
                        continue;
                    }
                    Count += 1.0;
                    Sum += V;
                    SumSquared += V * V;
                    Low = min(Low, V);
                    High = max(High, V);
                }
                float4 Mean = Sum / Count;
                float4 Sigma = sqrt(max(SumSquared / Count - Mean * Mean, float4(0.0, 0.0, 0.0, 0.0)));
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
    float3 Accumulated = float3(0.0, 0.0, 0.0);
    float Transmittance = 1.0;
    float PreviousDepth = SliceToDepth(Fog, 0.0);
    for (uint Z = 0u; Z < Fog.GridZ; ++Z) {
        uint Index = FroxelIndex(Fog, Id.x, Id.y, Z);
        float4 Value = max(FroxelReadBuffers[NonUniformResourceIndex(Push.ScatterCurrentBindless)][Index], 0.0);
        float NextDepth = SliceToDepth(Fog, float(Z + 1u));
        float Thickness = NextDepth - PreviousDepth;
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

float LoadViewDepth(GpuSceneGlobals Globals, GpuFogParams Fog, float2 Uv) {
    return LinearViewDepth(
        Globals, Fog, BindlessTextures[NonUniformResourceIndex(Push.DepthTextureBindless)].SampleLevel(Uv, 0.0).r);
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

[shader("fragment")]
float4 ApplyFragment(FullscreenOutput Input) : SV_Target0 {
    GpuSceneGlobals Globals = LoadGlobals();
    GpuFogParams Fog = LoadFogParams();

    float ViewDepth = LoadViewDepth(Globals, Fog, Input.Uv);

    float2 PixelPosition = Input.Position.xy;
    float4 Volume = FogInFrontOf(Fog, Push.IntegratedBindless, PixelPosition, ViewDepth);
    float3 Scatter = max(Volume.rgb, float3(0.0, 0.0, 0.0));
    float Transmittance = saturate(Volume.a);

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
    return float4(Scatter, Transmittance);
}
