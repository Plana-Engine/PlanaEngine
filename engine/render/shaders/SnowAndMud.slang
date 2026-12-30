#include "SkyCover.slang"

uint HashCell(int2 Cell, uint Salt) {
    const uint2 Wrapped = asuint(Cell);
    uint State = Wrapped.x * 747796405u + Wrapped.y * 2891336453u + Salt * 1181783497u + 2246822519u;
    State = ((State >> ((State >> 28u) + 4u)) ^ State) * 277803737u;
    return (State >> 22u) ^ State;
}

float Hash01(uint Hash) {
    return float(Hash >> 8u) * (1.0 / 16777216.0);
}

// Smooth noise from 0 to 1. A cell must divide the period of the world pattern, so that no seam shows where it wraps.
float GroundNoise(float2 WrappedXzM, float CellM, uint Salt) {
    const int CellsPerPeriod = int(float(WorldPatternPeriodM) / CellM + 0.5);
    const float2 Position = WrappedXzM / CellM;
    const int2 Cell = int2(floor(Position));
    const float2 F = Position - float2(Cell);
    const float2 S = F * F * F * (F * (F * 6.0 - 15.0) + 10.0);
    float Corners[4];
    [unroll]
    for (int Index = 0; Index < 4; ++Index) {
        const int2 Corner = Cell + int2(Index & 1, Index >> 1);
        const int2 Tiled = ((Corner % CellsPerPeriod) + CellsPerPeriod) % CellsPerPeriod;
        Corners[Index] = Hash01(HashCell(Tiled, Salt));
    }
    return lerp(lerp(Corners[0], Corners[1], S.x), lerp(Corners[2], Corners[3], S.x), S.y);
}

// Smooth swells around 0, mostly between -0.5 and 0.5. Unlike `GroundNoise` its slopes show no grid.
float GroundSwell(float2 WrappedXzM, float CellM, uint Salt) {
    const int CellsPerPeriod = int(float(WorldPatternPeriodM) / CellM + 0.5);
    const float2 Position = WrappedXzM / CellM;
    const int2 Cell = int2(floor(Position));
    const float2 F = Position - float2(Cell);
    const float2 S = F * F * F * (F * (F * 6.0 - 15.0) + 10.0);
    float Corners[4];
    [unroll]
    for (int Index = 0; Index < 4; ++Index) {
        const int2 Corner = int2(Index & 1, Index >> 1);
        const int2 Tiled = (((Cell + Corner) % CellsPerPeriod) + CellsPerPeriod) % CellsPerPeriod;
        const float Turn = Hash01(HashCell(Tiled, Salt)) * (2.0 * Pi);
        Corners[Index] = dot(float2(cos(Turn), sin(Turn)), F - float2(Corner));
    }
    return lerp(lerp(Corners[0], Corners[1], S.x), lerp(Corners[2], Corners[3], S.x), S.y);
}

#include "GroundMarks.slang"

struct SnowAndMud {
    float Dampness; // of mud that was opened
    float Snow; // share of the surface under snow
    float3 SnowNormal;
    float3 SnowColor;
    float SnowRoughness;
    float SnowAo;
    // The ground itself where feet and bodies pressed into it.
    float2 MudSlope; // how it climbs along x and z
    float MudAo;
};

static const float3 FreshSnowColor = float3(0.87, 0.88, 0.90);
static const float3 PackedSnowColor = float3(0.74, 0.79, 0.86);
static const float FreshSnowRoughness = 0.82;
static const float PackedSnowRoughness = 0.62;

// From 0 to 1, what of the ground stays bare when little snow lies.
float BareGround(float2 WrappedXzM) {
    return GroundNoise(WrappedXzM, 2.0, 4u) * 0.5 + GroundNoise(WrappedXzM, 0.25, 5u) * 0.35 +
           GroundNoise(WrappedXzM, 0.03125, 6u) * 0.15;
}

float HoldOnSlope(float NormalY) {
    return smoothstep(0.35, 0.8, NormalY);
}

float3 SnowReliefNormal(float2 WrappedXzM, float3 GeomN, float PixelM) {
    static const float3 CellsM = float3(1.0, 0.125, 0.0078125);
    static const float3 HeightsM = float3(0.05, 0.004, 0.00015);
    // The wind smoothed some patches and left others rough.
    const float Rough = saturate(0.5 + 1.4 * GroundSwell(WrappedXzM, 2.0, 43u));
    float2 Slope = float2(0.0, 0.0);
    [unroll]
    for (uint Octave = 0u; Octave < 3u; ++Octave) {
        const float CellM = CellsM[Octave];
        const float Visible = saturate(2.0 - 2.0 * PixelM / CellM);
        if (Visible > 0.0) {
            const float StepM = CellM * 0.2;
            const float Here = GroundSwell(WrappedXzM, CellM, 40u + Octave);
            const float2 Rise = float2(GroundSwell(WrappedXzM + float2(StepM, 0.0), CellM, 40u + Octave),
                                       GroundSwell(WrappedXzM + float2(0.0, StepM), CellM, 40u + Octave)) - Here;
            Slope += Rise / StepM * (HeightsM[Octave] * Visible * (Octave == 1u ? Rough : 1.0));
        }
    }
    return normalize(GeomN - float3(Slope.x, 0.0, Slope.y));
}

// Flat crystals on snow that mirror the sun: how bright they shine as a share of the sun's light on them. They stay at
// their places, and with the distance fewer and larger ones stand for all.
float SnowSparkle(float2 WrappedXzM, float3 N, float3 H, float PixelM) {
    static const float CrystalM = 0.004;
    static const float LargestVisiblePixelM = 0.03;
    static const float Brightness = 1.6;
    const float Visible = saturate(2.0 - 2.0 * PixelM / LargestVisiblePixelM);
    if (Visible <= 0.0) {
        return 0.0;
    }
    const float Size = max(log2(1.2 * PixelM / CrystalM), 0.0);
    float Sum = 0.0;
    [unroll]
    for (uint Step = 0u; Step < 2u; ++Step) {
        const float Level = floor(Size) + float(Step);
        const float2 Place = WrappedXzM / (CrystalM * exp2(Level));
        const int2 Cell = int2(floor(Place));
        const uint Hash = HashCell(Cell, 90u + uint(Level));
        const float3 Tilt = float3(Hash01(Hash), Hash01(HashCell(Cell, Hash)), Hash01(HashCell(Cell, Hash + 1u))) - 0.5;
        const float Mirrors = smoothstep(0.996, 0.9995, dot(normalize(N + 1.5 * Tilt), H));
        const float Round = 1.0 - smoothstep(0.15, 0.42, length(Place - float2(Cell) - 0.5));
        Sum += Mirrors * Round * abs(1.0 - float(Step) - frac(Size));
    }
    return Sum * Brightness * Visible;
}

// How a surface takes part in what lies on the ground.
struct GroundRole {
    bool KeepsSnow; // not for what moves by itself; no snow gathers on that
    bool IsSnow; // the top of the snow itself
    bool Sways; // in the wind, as plants do

    bool TakesMarks() { // of feet and bodies
        return KeepsSnow && !Sways;
    }
};

// The snow on a surface at P, and what those who walked there pressed into the ground.
SnowAndMud EvaluateSnowAndMud(GpuSceneGlobals Globals, float3 P, float3 GeomN, float3 N, float PixelM,
                              float SnowHold, GroundRole Role) {
    SnowAndMud Out;
    Out.Dampness = 0.0;
    Out.Snow = 0.0;
    Out.SnowNormal = N;
    Out.SnowColor = FreshSnowColor;
    Out.SnowRoughness = FreshSnowRoughness;
    Out.SnowAo = 1.0;
    Out.MudSlope = float2(0.0, 0.0);
    Out.MudAo = 1.0;
    const bool IsSnowy = Role.IsSnow || (Globals.SnowDepthM > 0.0 && Role.KeepsSnow && GeomN.y > 0.2);
    MarkedGround Marks = MarkedGround::Untouched();
    const float2 WrappedXzM = (P + Globals.PatternOriginAndTime.xyz).xz;
    if (Role.TakesMarks() && GeomN.y > 0.5) {
        Marks = EvaluateGroundMarks(Globals, P, WrappedXzM, PixelM);
        Out.MudSlope = Marks.MudSlope;
        Out.MudAo = Marks.MudAo;
        // Mud is damp where it was opened.
        Out.Dampness = 0.45 * saturate(Marks.MudDepthM / 0.02);
    }
    if (!IsSnowy) {
        return Out;
    }
    // From a little outside the surface, so that a wall does not count as its own roof.
    const float Open =
        Role.IsSnow ? 1.0 : SampleSkyOpenness(Globals, P + GeomN * 0.12 + float3(0.0, 0.04, 0.0), 0.35);
    if (Open <= 0.0) {
        return Out;
    }
    // Snow holds on what faces up, first in the hollows and last on the steep parts.
    const float Upward = SnowHold * HoldOnSlope(lerp(GeomN.y, N.y, 0.35));
    // Fine patches would slide over a leaf that sways.
    const float Bare = Role.Sways ? GroundNoise(WrappedXzM, 2.0, 4u) * 0.5 + 0.25 : BareGround(WrappedXzM);
    Out.Snow = Role.IsSnow ? 1.0
                           : smoothstep(0.0, 0.18, Upward * 1.25 - Bare) *
                                 smoothstep(0.3, 0.7, Open + 0.6 * (0.5 - Bare));
    static const float DustOnLeaves = 0.28;
    Out.Snow *= Role.Sways ? DustOnLeaves : 1.0;
    // Feet reach the ground through thin snow.
    const float LeftM = Globals.SnowDepthM - Marks.SnowDepthM + 0.004 * (Bare - 0.5);
    Out.Snow *= !Role.IsSnow && Marks.SnowDepthM > 0.0 ? smoothstep(0.001, 0.008, LeftM) : 1.0;
    if (Out.Snow > 0.0) {
        Out.SnowNormal = SnowReliefNormal(WrappedXzM, GeomN, PixelM);
        Out.SnowNormal = normalize(Out.SnowNormal - float3(Marks.SnowSlope.x, 0.0, Marks.SnowSlope.y));
        const float Packed = saturate(Marks.SnowDepthM / max(0.7 * Globals.SnowDepthM, 0.01));
        Out.SnowColor = lerp(FreshSnowColor, PackedSnowColor, Packed);
        Out.SnowRoughness = lerp(FreshSnowRoughness, PackedSnowRoughness, Packed);
        Out.SnowAo = Marks.SnowAo;
    }
    return Out;
}

// From 0 to 1, how much of its full depth the snow has at P. It gets thin toward what does not hold it.
float SnowFullness(GpuSceneGlobals Globals, float3 P, float2 WrappedXzM, float NormalY, float SnowHold) {
    const float Open = SampleSkyOpenness(Globals, P + float3(0.0, 0.16, 0.0), 0.35);
    const float Held = 1.35 * SnowHold * HoldOnSlope(NormalY) * smoothstep(0.2, 0.8, Open);
    // Without the finest patches of `BareGround`, which the cells of the mesh cannot show.
    const float Bare = GroundNoise(WrappedXzM, 2.0, 4u) * 0.55 +
                       GroundNoise(WrappedXzM, 0.5, 5u) * 0.25 + GroundNoise(WrappedXzM, 0.125, 6u) * 0.12 + 0.04;
    return smoothstep(0.0, 0.6, Held - Bare);
}

// How far the top of the snow lies above the ground at P, for the mesh of the snow. Below 0 where there is none.
float SnowSurfaceHeightM(GpuSceneGlobals Globals, float3 P, float Fullness, float CellM) {
    static const float HiddenM = -0.04;
    if (Fullness <= 0.0) {
        return HiddenM;
    }
    const float HeightM = Globals.SnowDepthM + SnowMarkHeightM(Globals, P, CellM);
    return lerp(HiddenM, HeightM, Fullness * smoothstep(0.001, 0.008, HeightM));
}
