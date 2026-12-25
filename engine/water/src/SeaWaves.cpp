#include "plana/water/SeaWaves.h"

#include <cmath>
#include <numbers>
#include <span>
#include <utility>

#include "plana/core/Random.h"
#include "plana/water/ShoreWaves.h"
#include "plana/water/WaterComponents.h"

namespace plana::water {

namespace {

constexpr u32 Cells = SeaWavePatch::Cells;
constexpr u32 CellCount = Cells * Cells;
constexpr f32 GravityMps2 = 9.81f;
constexpr f32 Pi = std::numbers::pi_v<f32>;

// None is a multiple of another, so the three together do not visibly repeat.
constexpr std::array<f32, SeaSurface::PatchCount> PatchSizesM = {173.0f, 41.0f, 9.7f};
// The longest wave of a patch goes this many times into it.
constexpr f32 FewestWavesPerPatch = 6.0f;
// Pulls the water toward the crests, which makes them sharper than the troughs.
constexpr f32 Choppiness = 1.15f;

[[nodiscard]] f32 AngularSpeedOf(f32 WaveNumber, f32 DepthM) {
    return std::sqrt(GravityMps2 * WaveNumber * std::tanh(WaveNumber * DepthM));
}

struct WindSea {
    SeaComponent Sea;
    f32 PeakSpeed = 0.0f;
    f32 Energy = 0.0f;

    explicit WindSea(SeaComponent InSea)
        : Sea(std::move(InSea)) {
        const f32 FetchM = Sea.FetchKm * 1000.0f;
        const f32 Wind = Sea.WindSpeedMps;
        PeakSpeed = 22.0f * std::cbrt(GravityMps2 * GravityMps2 / (Wind * FetchM));
        Energy = 0.076f * std::pow(Wind * Wind / (FetchM * GravityMps2), 0.22f);
    }

    // JONSWAP, lowered in shallow water as Kitaigorodskii found.
    [[nodiscard]] f32 EnergyAt(f32 Speed) const {
        const f32 Width = Speed <= PeakSpeed ? 0.07f : 0.09f;
        const f32 FromPeak = (Speed - PeakSpeed) / (Width * PeakSpeed);
        const f32 Peak = std::pow(3.3f, std::exp(-0.5f * FromPeak * FromPeak));
        const f32 Falloff = std::exp(-1.25f * std::pow(PeakSpeed / Speed, 4.0f));
        const f32 DepthSpeed = std::min(Speed * std::sqrt(Sea.DepthM / GravityMps2), 2.0f);
        const f32 Shallow = DepthSpeed <= 1.0f ? 0.5f * DepthSpeed * DepthSpeed
                                               : 1.0f - 0.5f * (2.0f - DepthSpeed) * (2.0f - DepthSpeed);
        return Energy * GravityMps2 * GravityMps2 / std::pow(Speed, 5.0f) * Falloff * Peak * Shallow;
    }

    // Donelan and Banner: waves near the peak run with the wind, shorter ones spread out.
    [[nodiscard]] f32 SpreadAt(f32 Speed, f32 AngleRad) const {
        const f32 Ratio = Speed / PeakSpeed;
        f32 Narrowness = 0.0f;
        if (Ratio < 0.95f) {
            Narrowness = 2.61f * std::pow(std::max(Ratio, 0.56f), 1.3f);
        } else if (Ratio < 1.6f) {
            Narrowness = 2.28f * std::pow(Ratio, -1.3f);
        } else {
            Narrowness = std::pow(10.0f, -0.4f + 0.8393f * std::exp(-0.567f * std::log(Ratio * Ratio)));
        }
        const f32 Sech = 1.0f / std::cosh(Narrowness * AngleRad);
        return Narrowness * Sech * Sech / (2.0f * std::tanh(Narrowness * Pi));
    }

    // Energy per area of wave vectors.
    [[nodiscard]] f32 DensityAt(const core::Vec2& WaveVector) const {
        const f32 WaveNumber = glm::length(WaveVector);
        const f32 Speed = AngularSpeedOf(WaveNumber, Sea.DepthM);
        const f32 Tanh = std::tanh(WaveNumber * Sea.DepthM);
        const f32 SpeedPerWaveNumber =
            GravityMps2 * (Tanh + WaveNumber * Sea.DepthM * (1.0f - Tanh * Tanh)) / (2.0f * Speed);
        const f32 AngleRad = std::atan2(WaveVector.x, -WaveVector.y);
        return EnergyAt(Speed) * SpreadAt(Speed, AngleRad) * SpeedPerWaveNumber / WaveNumber;
    }
};

[[nodiscard]] core::Vec2 NextGaussianPair(core::RandomStream& Random) {
    const f32 Radius = std::sqrt(-2.0f * std::log(1.0f - Random.NextFloat01()));
    const f32 AngleRad = 2.0f * Pi * Random.NextFloat01();
    return Radius * core::Vec2{std::cos(AngleRad), std::sin(AngleRad)};
}

[[nodiscard]] f32 SignedFrequency(u32 Index) {
    return Index < Cells / 2u ? static_cast<f32>(Index) : static_cast<f32>(Index) - static_cast<f32>(Cells);
}

[[nodiscard]] core::Vec2 MultiplyComplex(const core::Vec2& A, const core::Vec2& B) {
    return {A.x * B.x - A.y * B.y, A.x * B.y + A.y * B.x};
}

// Two fields of real numbers, transformed together as the real and imaginary part of one.
struct FieldPair {
    std::vector<f32> First = std::vector<f32>(CellCount);
    std::vector<f32> Second = std::vector<f32>(CellCount);

    void Set(u32 Cell, const core::Vec2& A, const core::Vec2& B) {
        First[Cell] = A.x - B.y;
        Second[Cell] = A.y + B.x;
    }
};

struct TransformTables {
    std::array<core::Vec2, Cells / 2u> Roots{};
    std::array<u32, Cells> Reversed{};

    TransformTables() {
        for (u32 Index = 0; Index < Cells / 2u; ++Index) {
            const f32 AngleRad = 2.0f * Pi * static_cast<f32>(Index) / static_cast<f32>(Cells);
            Roots[Index] = {std::cos(AngleRad), std::sin(AngleRad)};
        }
        for (u32 Index = 1; Index < Cells; ++Index) {
            Reversed[Index] = Reversed[Index / 2u] / 2u + (Index % 2u) * (Cells / 2u);
        }
    }
};

// One step of the transform on whole rows at once, which the compiler turns into vector instructions.
void CombineRows(
    std::span<f32> FirstA,
    std::span<f32> SecondA,
    std::span<f32> FirstB,
    std::span<f32> SecondB,
    const core::Vec2& Root
) {
    for (u32 X = 0; X < Cells; ++X) {
        const f32 First = FirstB[X] * Root.x - SecondB[X] * Root.y;
        const f32 Second = FirstB[X] * Root.y + SecondB[X] * Root.x;
        FirstB[X] = FirstA[X] - First;
        SecondB[X] = SecondA[X] - Second;
        FirstA[X] += First;
        SecondA[X] += Second;
    }
}

// Sums the waves along z, then swaps x and z.
void TransformColumns(FieldPair& Field, FieldPair& Scratch, const TransformTables& Tables) {
    for (u32 Z = 0; Z < Cells; ++Z) {
        const std::ptrdiff_t From = static_cast<std::ptrdiff_t>(Tables.Reversed[Z]) * Cells;
        const std::ptrdiff_t To = static_cast<std::ptrdiff_t>(Z) * Cells;
        std::copy_n(Field.First.begin() + From, Cells, Scratch.First.begin() + To);
        std::copy_n(Field.Second.begin() + From, Cells, Scratch.Second.begin() + To);
    }
    const auto RowOf = [](std::vector<f32>& Values, u32 Z) {
        return std::span(Values).subspan(static_cast<usize>(Z) * Cells, Cells);
    };
    for (u32 Span = 2u; Span <= Cells; Span *= 2u) {
        for (u32 Start = 0; Start < Cells; Start += Span) {
            for (u32 Offset = 0; Offset < Span / 2u; ++Offset) {
                const u32 A = Start + Offset;
                const u32 B = A + Span / 2u;
                CombineRows(
                    RowOf(Scratch.First, A),
                    RowOf(Scratch.Second, A),
                    RowOf(Scratch.First, B),
                    RowOf(Scratch.Second, B),
                    Tables.Roots[static_cast<usize>(Offset) * (Cells / Span)]
                );
            }
        }
    }
    for (u32 Z = 0; Z < Cells; ++Z) {
        for (u32 X = 0; X < Cells; ++X) {
            Field.First[X * Cells + Z] = Scratch.First[Z * Cells + X];
            Field.Second[X * Cells + Z] = Scratch.Second[Z * Cells + X];
        }
    }
}

void SumWaves(FieldPair& Field, FieldPair& Scratch) {
    static const TransformTables Tables;
    TransformColumns(Field, Scratch, Tables);
    TransformColumns(Field, Scratch, Tables);
}

}  // namespace

ShoreWaveTrain ShoreWaveTrain::From(const SeaComponent& Sea) {
    const WindSea Wind(Sea);
    constexpr u32 Steps = 64;
    const f32 StepSpeed = 4.0f * Wind.PeakSpeed / static_cast<f32>(Steps);
    f32 HeightVariance = 0.0f;
    for (u32 Step = 0; Step < Steps; ++Step) {
        HeightVariance += StepSpeed * Wind.EnergyAt((static_cast<f32>(Step) + 0.5f) * StepSpeed);
    }
    // Only the larger waves make it to the beach as single ones, farther apart than they are out at sea.
    const f32 HighestThirdM = 4.0f * std::sqrt(HeightVariance);
    return {.HeightM = 0.55f * HighestThirdM, .PeriodSec = 1.5f * 2.0f * Pi / Wind.PeakSpeed};
}

const core::TypeDescriptor& SeaComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SeaComponent>(
            "Open water with wind waves that run along the entity's -Z; its height is the tide"
        )
            .Field("HalfExtentsXzM", &SeaComponent::HalfExtentsXzM)
            .Describe("Half the size of the surface along the entity's X and Z")
            .Field("DepthM", &SeaComponent::DepthM)
            .Describe("From the still surface down to the bottom; shallow water makes lower waves")
            .AtLeast(0.1)
            .Field("WindSpeedMps", &SeaComponent::WindSpeedMps)
            .Describe("Wind that raised the waves: 4 is a light breeze, 8 fresh, 15 near a gale")
            .AtLeast(0.5)
            .Field("FetchKm", &SeaComponent::FetchKm)
            .Describe("How far the wind blew over open water; a longer way makes higher and longer waves")
            .AtLeast(0.1)
            .Field("Material", &SeaComponent::Material)
            .Describe("Cooked material key; its shader reads the waves. Empty: the sea moves things but is not seen")
            .Build();
    return Descriptor;
}

SeaWaves::SeaWaves(const SeaComponent& Sea) {
    const WindSea Wind(Sea);
    for (usize Patch = 0; Patch < SeaSurface::PatchCount; ++Patch) {
        const f32 StepRadPerM = 2.0f * Pi / PatchSizesM[Patch];
        const f32 LongestWaveNumber = Patch == 0u ? 0.0f : FewestWavesPerPatch * StepRadPerM;
        const f32 ShortestWaveNumber = Patch + 1u < SeaSurface::PatchCount
            ? FewestWavesPerPatch * 2.0f * Pi / PatchSizesM[Patch + 1u]
            : 0.5f * static_cast<f32>(Cells) * StepRadPerM;
        core::RandomStream Random = core::RandomStream::FromKeys({Patch});
        std::vector<core::Vec2> Heights(CellCount, core::Vec2{0.0f, 0.0f});
        Waves[Patch].resize(CellCount);
        for (u32 Cell = 0; Cell < CellCount; ++Cell) {
            const core::Vec2 Gaussian = NextGaussianPair(Random);
            Wave& Out = Waves[Patch][Cell];
            Out.WaveVector = StepRadPerM * core::Vec2{SignedFrequency(Cell % Cells), SignedFrequency(Cell / Cells)};
            const f32 WaveNumber = glm::length(Out.WaveVector);
            if (WaveNumber <= LongestWaveNumber || WaveNumber > ShortestWaveNumber) {
                continue;
            }
            Out.AngularSpeed = AngularSpeedOf(WaveNumber, Sea.DepthM);
            Heights[Cell] = Gaussian * (0.5f * StepRadPerM * std::sqrt(Wind.DensityAt(Out.WaveVector)));
        }
        for (u32 Cell = 0; Cell < CellCount; ++Cell) {
            const u32 Opposite = ((Cells - Cell / Cells) % Cells) * Cells + (Cells - Cell % Cells) % Cells;
            Waves[Patch][Cell].Along = Heights[Cell];
            Waves[Patch][Cell].Against = {Heights[Opposite].x, -Heights[Opposite].y};
        }
    }
}

SeaWavePatch SeaWaves::Simulate(usize PatchIndex, f64 TimeSec) const {
    FieldPair HeightAndOffsetX;
    FieldPair OffsetZAndSlopeX;
    FieldPair SlopeZAndStretchX;
    FieldPair StretchZAndShear;
    FieldPair Velocity;
    FieldPair VelocityZ;
    for (u32 Cell = 0; Cell < CellCount; ++Cell) {
        const Wave& Source = Waves[PatchIndex][Cell];
        if (Source.AngularSpeed <= 0.0f) {
            continue;
        }
        const f32 TurnedRad =
            static_cast<f32>(std::fmod(static_cast<f64>(Source.AngularSpeed) * TimeSec, 2.0 * std::numbers::pi));
        const core::Vec2 Turn{std::cos(TurnedRad), -std::sin(TurnedRad)};
        const core::Vec2 Along = MultiplyComplex(Source.Along, Turn);
        const core::Vec2 Against = MultiplyComplex(Source.Against, {Turn.x, -Turn.y});
        const core::Vec2 Height = Along + Against;
        const core::Vec2 Quarter{-Height.y, Height.x};
        const core::Vec2 Difference = Along - Against;
        const core::Vec2 Rise = Source.AngularSpeed * core::Vec2{Difference.y, -Difference.x};
        const core::Vec2 RiseQuarter{-Rise.y, Rise.x};
        const core::Vec2 K = Source.WaveVector;
        const core::Vec2 Direction = Choppiness * K / glm::length(K);
        HeightAndOffsetX.Set(Cell, Height, Direction.x * Quarter);
        OffsetZAndSlopeX.Set(Cell, Direction.y * Quarter, K.x * Quarter);
        SlopeZAndStretchX.Set(Cell, K.y * Quarter, -K.x * Direction.x * Height);
        StretchZAndShear.Set(Cell, -K.y * Direction.y * Height, -K.x * Direction.y * Height);
        Velocity.Set(Cell, Rise, Direction.x * RiseQuarter);
        VelocityZ.Set(Cell, Direction.y * RiseQuarter, {0.0f, 0.0f});
    }
    FieldPair Scratch;
    for (FieldPair* Field :
         {&HeightAndOffsetX, &OffsetZAndSlopeX, &SlopeZAndStretchX, &StretchZAndShear, &Velocity, &VelocityZ}) {
        SumWaves(*Field, Scratch);
    }

    SeaWavePatch Out{.SizeM = PatchSizesM[PatchIndex], .Points = std::vector<SeaPoint>(CellCount)};
    for (u32 Cell = 0; Cell < CellCount; ++Cell) {
        const f32 StretchX = 1.0f + SlopeZAndStretchX.Second[Cell];
        const f32 StretchZ = 1.0f + StretchZAndShear.First[Cell];
        const f32 Shear = StretchZAndShear.Second[Cell];
        // A folded crest would divide by zero.
        constexpr f32 LeastStretch = 0.35f;
        Out.Points[Cell] = {
            .OffsetM = {HeightAndOffsetX.Second[Cell], HeightAndOffsetX.First[Cell], OffsetZAndSlopeX.First[Cell]},
            .Fold = StretchX * StretchZ - Shear * Shear,
            .VelocityMps = {Velocity.Second[Cell], Velocity.First[Cell], VelocityZ.First[Cell]},
            .Slope = {
                OffsetZAndSlopeX.Second[Cell] / std::max(StretchX, LeastStretch),
                SlopeZAndStretchX.First[Cell] / std::max(StretchZ, LeastStretch)
            },
        };
    }
    return Out;
}

void SeaWavePatch::AddFoam(const SeaWavePatch* Earlier, f32 PassedSec) {
    constexpr f32 WhiteBelowFold = 0.80f;
    constexpr f32 WhitePerFold = 6.0f;
    constexpr f32 FoamLifeSec = 4.0f;
    const f32 Kept = std::exp(-PassedSec / FoamLifeSec);
    for (usize Index = 0; Index < Points.size(); ++Index) {
        const f32 New = std::clamp((WhiteBelowFold - Points[Index].Fold) * WhitePerFold, 0.0f, 1.0f);
        const f32 Old = Earlier != nullptr ? Earlier->Points[Index].Foam * Kept : 0.0f;
        Points[Index].Foam = std::max(New, Old);
    }
}

SeaPoint SeaWavePatch::Sample(const core::DVec2& PositionXzM) const {
    const f64 CellsPerM = static_cast<f64>(Cells) / static_cast<f64>(SizeM);
    const core::DVec2 At = PositionXzM * CellsPerM;
    const core::DVec2 Corner = glm::floor(At);
    const core::Vec2 Within{At - Corner};
    const auto Wrap = [](f64 Index) {
        const f64 Repeats = static_cast<f64>(Cells);
        return static_cast<u32>(Index - std::floor(Index / Repeats) * Repeats) % Cells;
    };
    const std::array<u32, 2> X = {Wrap(Corner.x), Wrap(Corner.x + 1.0)};
    const std::array<u32, 2> Z = {Wrap(Corner.y), Wrap(Corner.y + 1.0)};
    SeaPoint Out{.Fold = 0.0f};
    for (usize Index = 0; Index < 4u; ++Index) {
        const SeaPoint& Point = Points[Z[Index / 2u] * Cells + X[Index % 2u]];
        const f32 Weight =
            (Index % 2u == 0u ? 1.0f - Within.x : Within.x) * (Index / 2u == 0u ? 1.0f - Within.y : Within.y);
        Out.OffsetM += Weight * Point.OffsetM;
        Out.Fold += Weight * Point.Fold;
        Out.VelocityMps += Weight * Point.VelocityMps;
        Out.Slope += Weight * Point.Slope;
    }
    return Out;
}

SeaPoint SeaSurface::FindAt(const core::DVec2& PositionXzM, const core::Vec3& PatchesLeft) const {
    const auto SampleAll = [this, &PatchesLeft](const core::DVec2& Rest) {
        SeaPoint Sum;
        for (usize Patch = 0; Patch < PatchCount; ++Patch) {
            const SeaPoint Point = Patches[Patch].Sample(Rest);
            const f32 Left = PatchesLeft[static_cast<i32>(Patch)];
            Sum.OffsetM += Left * Point.OffsetM;
            Sum.Fold += Left * (Point.Fold - 1.0f);
            Sum.VelocityMps += Left * Point.VelocityMps;
            Sum.Slope += Left * Point.Slope;
        }
        return Sum;
    };
    // The waves also move water sideways: look for the water that is at this place now.
    constexpr u32 Tries = 4;
    core::DVec2 Rest = PositionXzM;
    for (u32 Try = 0; Try < Tries; ++Try) {
        const core::Vec3 OffsetM = SampleAll(Rest).OffsetM;
        Rest = PositionXzM - core::DVec2{OffsetM.x, OffsetM.z};
    }
    return SampleAll(Rest);
}

}  // namespace plana::water
