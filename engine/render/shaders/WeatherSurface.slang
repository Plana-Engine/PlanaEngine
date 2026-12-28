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

// Rings that drops make on standing water: the slope along x and z. Each cell gets a drop at its own time and place.
float2 RainRingSlope(float2 WrappedXzM, float TimeSec, float RainMmPerHour) {
    static const float CellM = 0.25;
    static const float LifeSec = 0.7;
    static const float MaxRadiusM = 0.12;
    static const float WaveLengthM = 0.022;
    const float DropShare = saturate(RainMmPerHour / 30.0) * 0.75 + 0.15;
    float2 Slope = float2(0.0, 0.0);
    [unroll]
    for (uint Layer = 0u; Layer < 3u; ++Layer) {
        const float2 Shifted = WrappedXzM + float(Layer) * float2(0.093, 0.171);
        const int2 Cell = int2(floor(Shifted / CellM));
        const float Phase = Hash01(HashCell(Cell, Layer));
        const float Turn = TimeSec / LifeSec + Phase;
        const uint Drop = HashCell(Cell, Layer + 8u + uint(Turn) * 16u);
        if (Hash01(Drop) > DropShare) {
            continue;
        }
        const float2 Center = (float2(Cell) + 0.5 +
                               (float2(Hash01(HashCell(Cell, Drop)), Hash01(HashCell(Cell, Drop + 1u))) - 0.5) *
                                   (1.0 - 2.0 * MaxRadiusM / CellM)) *
                              CellM;
        const float2 Away = Shifted - Center;
        const float DistanceM = max(length(Away), 1e-4);
        const float Age = frac(Turn);
        const float FromFront = DistanceM - Age * MaxRadiusM;
        const float Envelope = exp(-abs(FromFront) / (0.6 * WaveLengthM)) * (1.0 - Age) * (1.0 - Age);
        Slope += Away / DistanceM * (sin(FromFront * (2.0 * Pi / WaveLengthM)) * Envelope * 0.35);
    }
    return Slope;
}

struct WeatheredSurface {
    float Wetness; // as WetTheSurface takes it
    float Soaked; // share of the darkening of a soaked surface that rain brings
    float3 WaterNormal;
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
    static const float3 HeightsM = float3(0.05, 0.004, 0.0004);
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
    bool KeepsSnow; // not for what moves by itself; that does not stand in the rain long enough to soak either
    bool IsSnow; // the top of the snow itself
    bool Sways; // in the wind, as plants do

    bool TakesMarks() { // of feet and bodies
        return KeepsSnow && !Sways;
    }
};

// What the weather and those who walked there leave on a surface at P.
WeatheredSurface EvaluateWeatheredSurface(GpuSceneGlobals Globals, float3 P, float3 GeomN, float3 N, float PixelM,
                                          float SnowHold, GroundRole Role) {
    WeatheredSurface Out;
    Out.Wetness = 0.0;
    Out.Soaked = Role.KeepsSnow ? 0.5 : 0.2;
    Out.WaterNormal = float3(0.0, 1.0, 0.0);
    Out.Snow = 0.0;
    Out.SnowNormal = N;
    Out.SnowColor = FreshSnowColor;
    Out.SnowRoughness = FreshSnowRoughness;
    Out.SnowAo = 1.0;
    Out.MudSlope = float2(0.0, 0.0);
    Out.MudAo = 1.0;
    const bool IsWet = Globals.GroundWetness > 0.0;
    const bool IsSnowy = Role.IsSnow || (Globals.SnowCover > 0.0 && Role.KeepsSnow && GeomN.y > 0.2);
    MarkedGround Marks = MarkedGround::Untouched();
    const float2 WrappedXzM = (P + Globals.PatternOriginAndTime.xyz).xz;
    if (Role.TakesMarks() && GeomN.y > 0.5) {
        Marks = EvaluateGroundMarks(Globals, P, WrappedXzM, PixelM);
        Out.MudSlope = Marks.MudSlope;
        Out.MudAo = Marks.MudAo;
        // Even dry mud is damp where it was opened.
        Out.Wetness = 0.45 * saturate(Marks.MudDepthM / 0.02);
    }
    if (!IsWet && !IsSnowy) {
        return Out;
    }
    // From a little outside the surface, so that a wall does not count as its own roof.
    const float Open =
        Role.IsSnow ? 1.0 : SampleSkyOpenness(Globals, P + GeomN * 0.12 + float3(0.0, 0.04, 0.0), 0.35);
    if (Open <= 0.0) {
        return Out;
    }
    if (IsWet) {
        static const float RainedOnWetness = 0.92;
        // The film of water runs off a slope.
        const float Upward = saturate(GeomN.y * 0.6 + 0.4) * lerp(1.0, 0.7, smoothstep(0.003, 0.05, 1.0 - GeomN.y));
        Out.Wetness = max(Out.Wetness, Globals.GroundWetness * Open * RainedOnWetness * Upward);
        float Standing = 0.0;
        if (Globals.PuddleFill > 0.0 && GeomN.y > 0.98 && Open > 0.6) {
            const float Hollow = GroundNoise(WrappedXzM, 4.0, 1u) * 0.7 + GroundNoise(WrappedXzM, 1.0, 2u) * 0.24 +
                                 GroundNoise(WrappedXzM, 0.25, 3u) * 0.06;
            const float Shore = lerp(0.85, 0.57, Globals.PuddleFill);
            // What was squeezed out of a mark stands above the water.
            Standing = smoothstep(Shore - 0.13, Shore, Hollow - 8.0 * max(Marks.MudHeightM, 0.0));
        }
        if (Marks.MudDepthM > 0.0) {
            // Water gathers in the marks first, and rises in them as it rains on.
            const float DryDepthM = lerp(0.055, 0.028, max(Globals.PuddleFill, 0.35 * Globals.GroundWetness));
            Standing = max(Standing, Globals.GroundWetness * Open *
                                         smoothstep(DryDepthM - 0.004, DryDepthM + 0.002, -Marks.MudHeightM));
        }
        Out.Wetness = lerp(Out.Wetness, 1.0, Standing);
        Out.MudSlope *= 1.0 - smoothstep(0.75, 1.0, Standing);
        if (Globals.RainMmPerHour > 0.0 && Standing > 0.8) {
            const float Visible = saturate(1.5 - PixelM / 0.012);
            const float2 Slope =
                RainRingSlope(WrappedXzM, Globals.PatternOriginAndTime.w, Globals.RainMmPerHour) * Visible;
            Out.WaterNormal = normalize(float3(-Slope.x, 1.0, -Slope.y));
        }
    }
    if (IsSnowy) {
        // Snow holds on what faces up, first in the hollows and last on the steep parts.
        const float Upward = SnowHold * HoldOnSlope(lerp(GeomN.y, N.y, 0.35));
        // Fine patches would slide over a leaf that sways.
        const float Bare = Role.Sways ? GroundNoise(WrappedXzM, 2.0, 4u) * 0.5 + 0.25 : BareGround(WrappedXzM);
        Out.Snow = Role.IsSnow ? 1.0
                          : smoothstep(0.0, 0.18, Globals.SnowCover * Upward * 1.25 - Bare) *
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
    }
    return Out;
}

// From 0 to 1, how much of its full depth the snow has at P. It gets thin toward what does not hold it.
float SnowFullness(GpuSceneGlobals Globals, float3 P, float2 WrappedXzM, float NormalY, float SnowHold) {
    const float Open = SampleSkyOpenness(Globals, P + float3(0.0, 0.16, 0.0), 0.35);
    const float Held = 1.35 * Globals.SnowCover * SnowHold * HoldOnSlope(NormalY) * smoothstep(0.2, 0.8, Open);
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
    const float2 WrappedXzM = (P + Globals.PatternOriginAndTime.xyz).xz;
    const float HeightM = Globals.SnowDepthM + SnowMarkHeightM(Globals, P, WrappedXzM, CellM);
    return lerp(HiddenM, HeightM, Fullness * smoothstep(0.001, 0.008, HeightM));
}

struct DropsOnGlass {
    float Coverage;
    float4 Lens; // a drop shows the world upside down: the bright sky below, the dark ground above
    float3 N;
};

// One dome of water. The slope points away from the middle and is steepest at the rim.
void AddDrop(inout float Coverage, inout float2 Slope, float2 AwayM, float RadiusM, float PixelM) {
    const float Distance = length(AwayM) / RadiusM;
    const float Inside = 1.0 - smoothstep(1.0 - min(PixelM / RadiusM, 0.6), 1.0, Distance);
    if (Inside > Coverage) {
        Coverage = Inside;
        Slope = AwayM / RadiusM * 1.3;
    }
}

// Rain on a pane at P: drops that stay, and drops that run down where the pane is steep.
DropsOnGlass EvaluateDropsOnGlass(GpuSceneGlobals Globals, float3 P, float3 GeomN, float3 N, float PixelM) {
    static const float LargestVisiblePixelM = 0.006;
    DropsOnGlass Out;
    Out.Coverage = 0.0;
    Out.Lens = float4(0.0, 0.0, 0.0, 0.0);
    Out.N = N;
    const float Wetness = Globals.GroundWetness * saturate(1.5 - 1.5 * PixelM / LargestVisiblePixelM);
    if (Wetness <= 0.0) {
        return Out;
    }
    // Both faces of a pane show the drops on its outer face, and wind blows rain onto a pane below the edge of a roof.
    static const float OutsideM = 0.6;
    const float Open = max(SampleSkyOpenness(Globals, P + GeomN * OutsideM, 0.35),
                           SampleSkyOpenness(Globals, P - GeomN * OutsideM, 0.35));
    if (Open <= 0.0) {
        return Out;
    }
    const float Steepness = sqrt(saturate(1.0 - GeomN.y * GeomN.y));
    const float3 Side = Steepness > 0.1 ? normalize(cross(GeomN, float3(0.0, 1.0, 0.0))) : float3(1.0, 0.0, 0.0);
    const float3 Up = cross(Side, GeomN);
    const float3 WrappedP = P + Globals.PatternOriginAndTime.xyz;
    const float2 Place = float2(dot(WrappedP, Side), dot(WrappedP, Up));

    float Coverage = 0.0;
    float2 Slope = float2(0.0, 0.0);
    static const float2 CellsM = float2(0.017, 0.0085);
    [unroll]
    for (uint Layer = 0u; Layer < 2u; ++Layer) {
        const float CellM = CellsM[Layer];
        const int2 Cell = int2(floor(Place / CellM));
        const uint Hash = HashCell(Cell, 60u + Layer);
        const float Size = Hash01(HashCell(Cell, Hash));
        if (Hash01(Hash) < 0.55 * Wetness * Open) {
            const float RadiusM = CellM * lerp(0.1, 0.34, Size * Size * Size);
            const float2 Jitter = float2(Hash01(HashCell(Cell, Hash + 1u)), Hash01(HashCell(Cell, Hash + 2u))) - 0.5;
            const float2 Center = (float2(Cell) + 0.5 + Jitter * 0.4) * CellM;
            AddDrop(Coverage, Slope, Place - Center, RadiusM, PixelM);
        }
    }
    if (Steepness > 0.3 && Globals.RainMmPerHour > 0.0) {
        static const float ColumnM = 0.06;
        static const float RunM = 1.1;
        const int Column = int(floor(Place.x / ColumnM));
        const uint ColumnHash = HashCell(int2(Column, 0), 70u);
        const float SpeedMps = lerp(0.12, 0.3, Hash01(HashCell(int2(Column, 1), 70u))) * Steepness;
        const float Fallen = Place.y + Globals.PatternOriginAndTime.w * SpeedMps + Hash01(ColumnHash) * RunM;
        const int Run = int(floor(Fallen / RunM));
        const uint RunHash = HashCell(int2(Column, Run), 71u);
        if (Hash01(RunHash) < saturate(Globals.RainMmPerHour / 25.0) * 0.6 * Open) {
            const float AboveHeadM = Fallen - float(Run) * RunM - 0.05;
            const float Bend = sin(Place.y * 23.0 + Hash01(RunHash) * 40.0) * 0.004;
            const float AsideM = Place.x - (float(Column) + 0.5) * ColumnM - Bend;
            const float RadiusM = 0.0035;
            const float Trail = saturate(1.0 - AboveHeadM / 0.35);
            const float WidthM = RadiusM * lerp(0.25, 0.6, Trail);
            if (AboveHeadM > 0.0 && Trail > 0.0 && abs(AsideM) < 0.008) {
                // The running drop takes the ones in its way along.
                const float Swept = saturate(2.0 - abs(AsideM) / 0.004) * Trail;
                Coverage *= 1.0 - Swept;
                const float Film = (1.0 - smoothstep(WidthM * 0.4, WidthM, abs(AsideM))) * Trail * 0.6;
                if (Film > Coverage) {
                    Coverage = Film;
                    Slope = float2(AsideM / WidthM, 0.0);
                }
            }
            AddDrop(Coverage, Slope, float2(AsideM, AboveHeadM * 0.75), RadiusM, PixelM);
        }
    }
    Out.Coverage = Coverage;
    const float Brightness = lerp(0.02, 1.0, smoothstep(-0.9, 0.7, -Slope.y));
    Out.Lens = float4(Brightness.xxx, lerp(0.35, 0.9, saturate(dot(Slope, Slope))));
    Out.N = normalize(lerp(N, normalize(GeomN + Side * Slope.x + Up * Slope.y), Coverage));
    return Out;
}
