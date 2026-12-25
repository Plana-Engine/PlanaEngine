module SeaShore;

import PbrCommon;

// The waves that run up a beach. water::FindShoreWater (engine/water/src/ShoreWaves.cpp) works out the same heights for
// what floats; TestSea compares the two.

[[vk::binding(0, 0)]] Sampler2D BindlessTextures[];

static const float GravityMps2 = 9.81;
static const float SheetDepthM = 0.6; // where the water that runs up the beach is lost under the waves
static const float AshoreMarginM = 0.6; // a little past the shore, where arrival times no longer change fast

public struct ShoreWater {
    public float DepthM; // of the still water; below 0 on land
    public float HeightM; // of the wave over the still water
    public float2 LeanM; // how far the breaking crest has fallen forward
    public float Foam; // left by broken waves, 0 to 1
    public float Roller; // the white water that tumbles in front of a broken wave, 0 to 1
    public float SheetHeightM; // of the water that runs up the beach, over the still water
    public float BehindEdgeM; // from the front of that water back; below 0 where it has not come
    public float SheetFoam; // along the fronts of the waves in that water, 0 to 1
    public float2 SheetVelocityMps;
    public float SinceWetSec; // since water last covered the ground
};

uint Scramble(uint Value) {
    const uint Word = ((Value >> ((Value >> 28u) + 4u)) ^ Value) * 277803737u;
    return (Word >> 22u) ^ Word;
}

float Random01(uint A, uint B, uint C) {
    const uint Mixed =
        Scramble(Scramble((Scramble(A * 747796405u + 2891336453u) + B) * 747796405u + 2891336453u + C));
    return float(Mixed >> 8u) / 16777216.0;
}

// Smooth random values, 0 to 1, that differ from wave to wave.
float Unevenness(float2 PlaceM, float SizeM, int Wave, uint Kind) {
    const float2 At = PlaceM / SizeM;
    const float2 Corner = floor(At);
    const float2 Within = At - Corner;
    const float2 Blend = Within * Within * (3.0 - 2.0 * Within);
    const int2 Cell = int2(Corner);
    const uint Seed = uint(Wave) * 8u + Kind;
    const float4 Values = float4(
        Random01(uint(Cell.x), uint(Cell.y), Seed), Random01(uint(Cell.x + 1), uint(Cell.y), Seed),
        Random01(uint(Cell.x), uint(Cell.y + 1), Seed), Random01(uint(Cell.x + 1), uint(Cell.y + 1), Seed)
    );
    return lerp(lerp(Values.x, Values.y, Blend.x), lerp(Values.z, Values.w, Blend.x), Blend.y);
}

public struct SeaShore {
    public GpuSeaShore Data;

    public bool Exists() {
        return Data.GroundBindless != 0xFFFFFFFFu;
    }

    // From the space the origin and the axis are given in to the terrain of the beach.
    float2 ToBeach(float2 PositionXz) {
        const float2 From = PositionXz - Data.OriginM;
        return float2(dot(From, Data.AxisX), dot(From, float2(-Data.AxisX.y, Data.AxisX.x)));
    }

    float2 DirectionFromBeach(float2 Direction) {
        return Direction.x * Data.AxisX + Direction.y * float2(-Data.AxisX.y, Data.AxisX.x);
    }

    // Outside the map the sea is open and deep.
    public float DepthAt(float2 PositionXz) {
        const float2 Uv = (ToBeach(PositionXz) - Data.MinM) / Data.SizeM;
        if (!Exists() || any(Uv < 0.0) || any(Uv > 1.0)) {
            return 1000.0;
        }
        return Data.LevelM - BindlessTextures[NonUniformResourceIndex(Data.GroundBindless)].SampleLevel(Uv, 0.0).r;
    }

    // asset::SeaShoreArrival at the level of the sea.
    float4 ArrivalAt(float2 PlaceM) {
        const float2 Uv = (PlaceM - Data.MinM) / Data.SizeM;
        return lerp(
            BindlessTextures[NonUniformResourceIndex(Data.LowerLevelBindless)].SampleLevel(Uv, 0.0),
            BindlessTextures[NonUniformResourceIndex(Data.HigherLevelBindless)].SampleLevel(Uv, 0.0),
            Data.LevelBlend
        );
    }

    // SecondsAgo: 0 for now.
    public ShoreWater At(float2 PositionXz, float SecondsAgo) {
        ShoreWater Out;
        Out.DepthM = DepthAt(PositionXz);
        Out.HeightM = 0.0;
        Out.LeanM = float2(0.0, 0.0);
        Out.Foam = 0.0;
        Out.Roller = 0.0;
        Out.SheetHeightM = -1000.0;
        Out.BehindEdgeM = -1000.0;
        Out.SheetFoam = 0.0;
        Out.SheetVelocityMps = float2(0.0, 0.0);
        Out.SinceWetSec = Out.DepthM > 0.0 ? 0.0 : 1000.0;
        // Waves start to rise where the water is this many times as deep as they are high.
        const float RiseDepthM = 13.0 * Data.WaveHeightM;
        if (Out.DepthM >= RiseDepthM) {
            return Out;
        }
        const float2 PlaceM = ToBeach(PositionXz);
        const float4 Arrival = ArrivalAt(PlaceM);
        const float Strength = length(Arrival.yz);
        const float Slope = Arrival.w;
        if (Slope <= 0.0 || Strength <= 0.0) {
            return Out;
        }
        const float2 TravelOnBeach = Arrival.yz / Strength;
        const float2 Travel = DirectionFromBeach(TravelOnBeach);
        const float WetDepthM = max(Out.DepthM, 0.0);
        const float Pace = Data.PeriodSec / 6.8; // the shape below was tuned for waves this many seconds apart
        const float SincePassedSec = Data.TimeInWaveSec - SecondsAgo - Arrival.x;
        const bool SheetIsNear = Out.DepthM < SheetDepthM;
        // The run up starts when the wave gets to the shore in front of this place.
        const float2 AshoreM = PlaceM + TravelOnBeach * (WetDepthM / Slope + AshoreMarginM);
        const float SinceAshoreSec = SheetIsNear && WetDepthM > 0.0
            ? Data.TimeInWaveSec - SecondsAgo - ArrivalAt(AshoreM).x
            : SincePassedSec;
        const int Latest = int(floor(SincePassedSec / Data.PeriodSec));
        const int LatestAshore = int(floor(SinceAshoreSec / Data.PeriodSec));

        const float RunSlowdown = 0.82 * GravityMps2 * Slope;
        float RunUpM = 0.0;
        float RunUpMps = 0.0;
        for (int Wave = SheetIsNear ? LatestAshore - 3 : Latest - 1; Wave <= Latest + 2; ++Wave) {
            const int Number = Data.WaveNumber + Wave;
            const float Rough = Unevenness(PlaceM, 14.0, Number, 0u);
            const float Fine = Unevenness(PlaceM, 4.5, Number, 1u);
            const float HeightM = Data.WaveHeightM * Strength * (0.75 + 0.5 * Random01(uint(Number), 0u, 2u)) *
                (0.55 + 0.9 * Rough);
            const float LateSec = Pace *
                (1.3 * (Unevenness(PlaceM, 19.0, Number, 3u) - 0.5) + 0.35 * (Fine - 0.5) +
                 0.8 * (Random01(uint(Number), 0u, 5u) - 0.5));
            const float WaveSec = float(Wave) * Data.PeriodSec + LateSec;

            if (Wave >= Latest - 1) {
                const float Since = SincePassedSec - WaveSec;
                const float BreakDepthM = HeightM / 0.62 * (0.85 + 0.4 * Fine);
                const float Broken = 1.0 - smoothstep(0.72 * BreakDepthM, 1.12 * BreakDepthM, WetDepthM);
                const float Risen = min(HeightM * pow(max(WetDepthM, 0.3), -0.2), 0.62 * WetDepthM) *
                    (1.0 - smoothstep(0.3 * RiseDepthM, RiseDepthM, WetDepthM));
                const float Steep = 1.0 - smoothstep(0.9 * BreakDepthM, 3.2 * BreakDepthM, WetDepthM);
                const float LengthSec = Pace * (Since < 0.0 ? lerp(0.95, 0.13, Steep) : lerp(1.1, 0.85, Steep));
                const float Sech = 1.0 / cosh(min(1.6 * abs(Since) / LengthSec, 20.0));
                Out.HeightM += Risen * Sech * Sech;
                const float Lip = (1.0 - smoothstep(BreakDepthM, 1.5 * BreakDepthM, WetDepthM)) *
                    smoothstep(0.45 * BreakDepthM, 0.9 * BreakDepthM, WetDepthM);
                const float FromLip = (Since - 0.02) / 0.16;
                Out.LeanM += Travel * (1.5 * Risen * Lip * exp(-FromLip * FromLip));
                const float Front = smoothstep(-0.22, -0.02, Since);
                const float After = max(Since, 0.0);
                Out.Foam = max(Out.Foam, Broken * Front * (1.25 * exp(-After / 0.75) + 0.62 * exp(-After / 4.5)));
                Out.Roller = max(Out.Roller, Broken * Front * exp(-After / 0.55) * smoothstep(0.0, 0.12, WetDepthM));
            }
            // The water that runs up the beach is thrown up it like a stone, and gravity pulls it back.
            const float Ran = SinceAshoreSec - WaveSec + 0.25;
            if (SheetIsNear && Ran > 0.0) {
                const float StartMps = 1.04 * sqrt(GravityMps2 * HeightM) *
                    (0.88 + 0.24 * Unevenness(PlaceM, 2.3, Number, 4u));
                const float UpM = StartMps * Ran - 0.5 * RunSlowdown * Ran * Ran;
                if (UpM > RunUpM) {
                    RunUpM = UpM;
                    RunUpMps = StartMps - RunSlowdown * Ran;
                }
                const float NeededM = max(-Out.DepthM, 0.0) / Slope;
                const float Reach = StartMps * StartMps - 2.0 * RunSlowdown * NeededM;
                if (Reach > 0.0) {
                    const float ComesSec = (StartMps - sqrt(Reach)) / RunSlowdown;
                    const float LeavesSec = (StartMps + sqrt(Reach)) / RunSlowdown;
                    if (Ran > ComesSec) {
                        Out.SinceWetSec = min(Out.SinceWetSec, max(Ran - LeavesSec, 0.0));
                    }
                }
                const float BehindM = UpM + Out.DepthM / Slope;
                if (UpM > 0.0 && BehindM > 0.0) {
                    const float Fresh = exp(-Ran / 3.2);
                    const float Front = 0.9 * exp(-BehindM / 0.10) + (0.35 + 0.45 * Fresh) * exp(-BehindM / 1.1);
                    Out.SheetFoam = max(Out.SheetFoam, max(Front, 0.45 * exp(-BehindM / 5.0)) * (0.5 + 0.5 * Fresh));
                }
            }
        }
        Out.HeightM = min(Out.HeightM, 0.8 * WetDepthM);
        if (!SheetIsNear) {
            return Out;
        }
        Out.BehindEdgeM = RunUpM + Out.DepthM / Slope;
        Out.SheetHeightM = -Out.DepthM +
            0.3 * Slope * max(Out.BehindEdgeM, 0.0) * smoothstep(0.0, 0.5, Out.BehindEdgeM);
        Out.SheetVelocityMps = Travel * RunUpMps;
        return Out;
    }

    // How much of the wind waves is left in water this deep: long ones feel the bottom first.
    public static float3 WindWavesLeft(float DepthM) {
        return smoothstep(float3(1.0, 0.4, 0.02), float3(7.0, 3.5, 0.35), float3(DepthM));
    }
};

// The surface over the still water where the wind waves are this high.
public float ShoreSurfaceHeightM(ShoreWater Shore, float WindWavesM) {
    const float WavesM = WindWavesM + Shore.HeightM;
    if (Shore.DepthM >= SheetDepthM) {
        return WavesM;
    }
    const float BlendM = 0.05;
    const float Overlap = max(BlendM - abs(WavesM - Shore.SheetHeightM), 0.0) / BlendM;
    return max(WavesM, Shore.SheetHeightM) + 0.25 * BlendM * Overlap * Overlap;
}
