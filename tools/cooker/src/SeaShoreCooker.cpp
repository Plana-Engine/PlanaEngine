#include "plana/cooker/SeaShoreCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <limits>
#include <numbers>
#include <optional>
#include <queue>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "TerrainGrid.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/AssetPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::cooker {

namespace {

constexpr u32 BakeVersion = 1;  // raise it when the same file and terrain give another map, so that they cook again
constexpr f32 Unreached = std::numeric_limits<f32>::infinity();

[[nodiscard]] f32 WaveSpeedMps(f32 DepthM) {
    constexpr f32 GravityMps2 = 9.81f;
    constexpr f32 LeastDepthM = 0.03f;  // a wave would never get to water without depth
    return std::sqrt(GravityMps2 * std::max(DepthM, LeastDepthM));
}

using QueuedCell = std::pair<f32, u32>;
using NearestFirst = std::priority_queue<QueuedCell, std::vector<QueuedCell>, std::greater<>>;

// The beach at one height of the sea.
class ShoreAtLevel {
public:
    ShoreAtLevel(const asset::SeaShoreMap& InMap, const core::Vec2& InWaveDirection, f32 InLevelM)
        : Map(InMap)
        , CountX(InMap.Header.CellCountX)
        , CountZ(InMap.Header.CellCountZ)
        , CellSizeM(InMap.Header.CellSizeM)
        , WaveDirection(InWaveDirection)
        , LevelM(InLevelM)
        , TimesSec(InMap.CellsPerLevel(), Unreached) {}

    // Times count from the moment a wave in the open passes the middle of the terrain model.
    [[nodiscard]] std::vector<asset::SeaShoreArrival> Bake() {
        LetWavesIn();
        SpreadWaves();
        std::vector<asset::SeaShoreArrival> Arrivals(TimesSec.size());
        for (u32 Cell = 0; Cell < TimesSec.size(); ++Cell) {
            if (TimesSec[Cell] < Unreached) {
                const core::Vec2 Travel = FindTravel(Cell);
                Arrivals[Cell] = {.TimeSec = TimesSec[Cell], .TravelX = Travel.x, .TravelZ = Travel.y};
            }
        }
        CarryFromShore(Arrivals);
        SmoothLand(Arrivals);
        return Arrivals;
    }

private:
    [[nodiscard]] f32 DepthM(u32 Cell) const {
        return LevelM - Map.GroundHeightsM[Cell];
    }

    // Calls Visit(Neighbor, Side): 0 and 1 beside the cell along x, 2 and 3 along z, more for the corners.
    template <typename VisitType>
    void EachNeighbor(u32 Cell, u32 Sides, VisitType&& Visit) const {
        static constexpr std::array<core::IVec2, 8> Steps = {
            {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}}
        };
        const core::IVec2 At{static_cast<i32>(Cell % CountX), static_cast<i32>(Cell / CountX)};
        for (u32 Side = 0; Side < Sides; ++Side) {
            const core::IVec2 Next = At + Steps[Side];
            if (Next.x >= 0 && Next.y >= 0 && Next.x < static_cast<i32>(CountX) && Next.y < static_cast<i32>(CountZ)) {
                Visit((static_cast<u32>(Next.y) * CountX) + static_cast<u32>(Next.x), Side);
            }
        }
    }

    [[nodiscard]] core::Vec2 FromMiddleM(u32 Cell) const {
        const core::Vec2 At{static_cast<f32>(Cell % CountX), static_cast<f32>(Cell / CountX)};
        const core::Vec2 Middle = 0.5f * core::Vec2{static_cast<f32>(CountX - 1u), static_cast<f32>(CountZ - 1u)};
        return (At - Middle) * CellSizeM;
    }

    // Straight waves come in over the deep part of the sides that face them.
    void LetWavesIn() {
        const f32 OpenSpeed = WaveSpeedMps(LevelM - *std::ranges::min_element(Map.GroundHeightsM));
        for (u32 Cell = 0; Cell < TimesSec.size(); ++Cell) {
            const bool FacesWaves = (Cell % CountX == 0u && WaveDirection.x > 0.0f) ||
                (Cell % CountX == CountX - 1u && WaveDirection.x < 0.0f) ||
                (Cell / CountX == 0u && WaveDirection.y > 0.0f) ||
                (Cell / CountX == CountZ - 1u && WaveDirection.y < 0.0f);
            constexpr f32 DeepSpeedPart = 0.7f;
            if (FacesWaves && DepthM(Cell) > 0.0f && WaveSpeedMps(DepthM(Cell)) >= DeepSpeedPart * OpenSpeed) {
                TimesSec[Cell] = glm::dot(FromMiddleM(Cell), WaveDirection) / OpenSpeed;
                Queue.emplace(TimesSec[Cell], Cell);
            }
        }
    }

    // Fast marching: the earliest cell is settled first and gives its neighbors their times.
    void SpreadWaves() {
        while (!Queue.empty()) {
            const auto [TimeSec, Cell] = Queue.top();
            Queue.pop();
            if (TimeSec > TimesSec[Cell]) {
                continue;
            }
            EachNeighbor(Cell, 4u, [this](u32 Neighbor, u32) {
                if (DepthM(Neighbor) <= 0.0f) {
                    return;
                }
                const f32 Through = TimeThrough(Neighbor);
                if (Through < TimesSec[Neighbor]) {
                    TimesSec[Neighbor] = Through;
                    Queue.emplace(Through, Neighbor);
                }
            });
        }
    }

    // When a wave gets to the cell from the neighbors it has reached so far.
    [[nodiscard]] f32 TimeThrough(u32 Cell) const {
        std::array<f32, 2> Earliest = {Unreached, Unreached};
        EachNeighbor(Cell, 4u, [&](u32 Neighbor, u32 Side) {
            Earliest[Side / 2u] = std::min(Earliest[Side / 2u], TimesSec[Neighbor]);
        });
        const f32 CrossingSec = CellSizeM / WaveSpeedMps(DepthM(Cell));
        const auto [First, Second] = std::minmax(Earliest[0], Earliest[1]);
        const f32 Apart = Second - First;
        if (!(Apart < CrossingSec)) {
            return First + CrossingSec;
        }
        return 0.5f * (First + Second + std::sqrt((2.0f * CrossingSec * CrossingSec) - (Apart * Apart)));
    }

    // Waves go where time grows. Behind a cape they have turned far away from the open sea's waves and are weak.
    [[nodiscard]] core::Vec2 FindTravel(u32 Cell) const {
        core::Vec2 Growth{0.0f, 0.0f};
        EachNeighbor(Cell, 4u, [&](u32 Neighbor, u32 Side) {
            if (TimesSec[Neighbor] < Unreached) {
                Growth[static_cast<i32>(Side / 2u)] +=
                    (Side % 2u == 0u ? -1.0f : 1.0f) * (TimesSec[Neighbor] - TimesSec[Cell]);
            }
        });
        const f32 Length = glm::length(Growth);
        if (Length <= 0.0f) {
            return {0.0f, 0.0f};
        }
        const core::Vec2 Direction = Growth / Length;
        return Direction * glm::smoothstep(-0.2f, 0.6f, glm::dot(Direction, WaveDirection));
    }

    // From the ground around the cell, wide enough to pass over single stones.
    [[nodiscard]] f32 FindBeachSlope(u32 Cell) const {
        constexpr f32 ReachM = 2.0f;
        const u32 Reach = std::max(static_cast<u32>(std::lround(ReachM / CellSizeM)), 1u);
        const u32 X = Cell % CountX;
        const u32 Z = Cell / CountX;
        const std::array<u32, 2> ColumnsX = {X - std::min(X, Reach), std::min(X + Reach, CountX - 1u)};
        const std::array<u32, 2> RowsZ = {Z - std::min(Z, Reach), std::min(Z + Reach, CountZ - 1u)};
        const auto Climb = [this](u32 From, u32 To, u32 Cells) {
            return (Map.GroundHeightsM[To] - Map.GroundHeightsM[From]) /
                (static_cast<f32>(std::max(Cells, 1u)) * CellSizeM);
        };
        const core::Vec2 Slope{
            Climb((Z * CountX) + ColumnsX[0], (Z * CountX) + ColumnsX[1], ColumnsX[1] - ColumnsX[0]),
            Climb((RowsZ[0] * CountX) + X, (RowsZ[1] * CountX) + X, RowsZ[1] - RowsZ[0]),
        };
        constexpr f32 GentlestSlope = 0.02f;
        constexpr f32 SteepestSlope = 0.5f;
        return std::clamp(glm::length(Slope), GentlestSlope, SteepestSlope);
    }

    // Gives every cell the slope of the nearest shore, and dry cells also the wave that ends there.
    void CarryFromShore(std::vector<asset::SeaShoreArrival>& Arrivals) const {
        std::vector<f32> DistancesM(Arrivals.size(), Unreached);
        NearestFirst Nearest;
        for (u32 Cell = 0; Cell < Arrivals.size(); ++Cell) {
            bool Ashore = false;
            EachNeighbor(Cell, 4u, [&](u32 Neighbor, u32) {
                Ashore = Ashore || DepthM(Neighbor) <= 0.0f;
            });
            if (Ashore && TimesSec[Cell] < Unreached) {
                Arrivals[Cell].BeachSlope = FindBeachSlope(Cell);
                DistancesM[Cell] = 0.0f;
                Nearest.emplace(0.0f, Cell);
            }
        }
        while (!Nearest.empty()) {
            const auto [DistanceM, Cell] = Nearest.top();
            Nearest.pop();
            if (DistanceM > DistancesM[Cell]) {
                continue;
            }
            EachNeighbor(Cell, 8u, [&](u32 Neighbor, u32 Side) {
                const f32 Farther = DistanceM + (CellSizeM * (Side < 4u ? 1.0f : std::numbers::sqrt2_v<f32>));
                if (Farther >= DistancesM[Neighbor]) {
                    return;
                }
                DistancesM[Neighbor] = Farther;
                Nearest.emplace(Farther, Neighbor);
                if (TimesSec[Neighbor] < Unreached) {
                    Arrivals[Neighbor].BeachSlope = Arrivals[Cell].BeachSlope;
                } else {
                    Arrivals[Neighbor] = Arrivals[Cell];
                }
            });
        }
    }

    // Two dry cells side by side can belong to shores far apart.
    void SmoothLand(std::vector<asset::SeaShoreArrival>& Arrivals) const {
        constexpr f32 SmoothedM = 2.0f;
        const u32 Passes = static_cast<u32>(std::ceil((SmoothedM * SmoothedM) / (CellSizeM * CellSizeM)));
        for (u32 Pass = 0; Pass < Passes; ++Pass) {
            const std::vector<asset::SeaShoreArrival> Before = Arrivals;
            for (u32 Cell = 0; Cell < Arrivals.size(); ++Cell) {
                const bool Dry = TimesSec[Cell] == Unreached;
                core::Vec4 Sum{0.0f, 0.0f, 0.0f, 0.0f};
                f32 Count = 0.0f;
                EachNeighbor(Cell, 4u, [&](u32 Neighbor, u32) {
                    const asset::SeaShoreArrival& From = Before[Neighbor];
                    if (From.BeachSlope > 0.0f) {
                        Sum += core::Vec4{From.TimeSec, From.TravelX, From.TravelZ, From.BeachSlope};
                        Count += 1.0f;
                    }
                });
                if (Count > 0.0f) {
                    Sum /= Count;
                    Arrivals[Cell].BeachSlope = Sum.w;
                    if (Dry) {
                        Arrivals[Cell] = {.TimeSec = Sum.x, .TravelX = Sum.y, .TravelZ = Sum.z, .BeachSlope = Sum.w};
                    }
                }
            }
        }
    }

    const asset::SeaShoreMap& Map;
    u32 CountX;
    u32 CountZ;
    f32 CellSizeM;
    core::Vec2 WaveDirection;
    f32 LevelM;
    std::vector<f32> TimesSec;
    NearestFirst Queue;
};

[[nodiscard]] core::Result<asset::SerializedAssetContainer> PackSeaShoreMap(
    const asset::SeaShoreMap& Map,
    const core::Uuid& SourceHash
) {
    const std::array<asset::AssetChunkWriteInput, 3> Chunks = {{
        {.ChunkId = asset::ChunkSeaShoreHeader, .Payload = core::BytesOf(Map.Header)},
        {.ChunkId = asset::ChunkSeaShoreGround, .Payload = core::BytesOfArray(Map.GroundHeightsM)},
        {.ChunkId = asset::ChunkSeaShoreArrivals, .Payload = core::BytesOfArray(Map.Arrivals)},
    }};
    return asset::SerializeAssetContainer(asset::AssetKind::SeaShore, SourceHash, Chunks);
}

}  // namespace

bool IsSeaShoreFileName(std::string_view FileName) {
    const std::string Lower = ToLowerAscii(FileName);
    return Lower.size() > core::SeaShoreFileSuffix.size() && Lower.ends_with(core::SeaShoreFileSuffix);
}

core::Result<SeaShoreDescription> ParseSeaShoreDescription(std::string_view JsonText) {
    const core::Result<core::Json> Root = core::Json::Parse(JsonText);
    if (!Root) {
        return core::Fail(Root.error());
    }
    SeaShoreDescription Description{};
    core::JsonObjectReader Reader(*Root, "sea shore");
    Reader.ReadRequired("terrain", Description.Terrain);
    Reader.ReadRequired("cell_size_m", Description.CellSizeM);
    Reader.ReadRequired("wave_direction_xz", Description.WaveDirectionXz);
    Reader.ReadRequired("lowest_level_m", Description.LowestLevelM);
    Reader.ReadRequired("highest_level_m", Description.HighestLevelM);
    Reader.Read("level_step_m", Description.LevelStepM);
    const auto IsPositive = [](f32 Value) {
        return std::isfinite(Value) && Value > 0.0f;
    };
    if (!Reader.HasError() && !(IsPositive(Description.CellSizeM) && IsPositive(Description.LevelStepM))) {
        Reader.Fail("cell_size_m", "and level_step_m must be above 0");
    }
    if (!Reader.HasError() && !IsPositive(glm::length(Description.WaveDirectionXz))) {
        Reader.Fail("wave_direction_xz", "must point somewhere");
    }
    if (!Reader.HasError() &&
        !(std::isfinite(Description.LowestLevelM) && std::isfinite(Description.HighestLevelM) &&
          Description.HighestLevelM >= Description.LowestLevelM)) {
        Reader.Fail("highest_level_m", "must not be below lowest_level_m");
    }
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    Description.WaveDirectionXz = glm::normalize(Description.WaveDirectionXz);
    return Description;
}

core::Result<asset::SeaShoreMap> BakeSeaShore(
    const SeaShoreDescription& Description,
    std::span<const core::Vec3> Triangles,
    core::JobSystem& Jobs
) {
    const core::Result<WaterTerrain> Terrain = MeasureTerrain(Triangles, Description.CellSizeM);
    if (!Terrain) {
        return core::Fail(Terrain.error());
    }
    const f32 LevelSteps =
        std::ceil(((Description.HighestLevelM - Description.LowestLevelM) / Description.LevelStepM) - 1e-3f);
    constexpr f32 MostLevelSteps = 63.0f;
    if (LevelSteps > MostLevelSteps) {
        return core::Fail(core::ErrorCode::InvalidData, "there are more than 64 levels; raise level_step_m");
    }
    asset::SeaShoreMap Map{
        .Header = {
            .CellCountX = Terrain->CellCountX,
            .CellCountZ = Terrain->CellCountZ,
            .CellSizeM = Terrain->CellSizeM,
            .MinXM = Terrain->MinXzM.x,
            .MinZM = Terrain->MinXzM.y,
            .LevelCount = static_cast<u32>(LevelSteps) + 1u,
            .LowestLevelM = Description.LowestLevelM,
            .LevelStepM = Description.LevelStepM,
        },
    };
    f32 LowestGroundM = std::numeric_limits<f32>::max();
    for (const std::optional<f32>& GroundM : Terrain->GroundHeightsM) {
        LowestGroundM = std::min(LowestGroundM, GroundM.value_or(LowestGroundM));
    }
    Map.GroundHeightsM.reserve(Terrain->GroundHeightsM.size());
    for (const std::optional<f32>& GroundM : Terrain->GroundHeightsM) {
        Map.GroundHeightsM.push_back(GroundM.value_or(LowestGroundM));
    }

    std::vector<std::vector<asset::SeaShoreArrival>> Levels(Map.Header.LevelCount);
    Jobs.Wait(Jobs.DispatchBatch(Map.Header.LevelCount, [&](u32 Level) {
        const f32 LevelM = Description.LowestLevelM + (static_cast<f32>(Level) * Description.LevelStepM);
        Levels[Level] = ShoreAtLevel(Map, Description.WaveDirectionXz, LevelM).Bake();
    }));
    // The same moment for all levels, so that the tide does not shift the waves.
    f32 EarliestShoreSec = std::numeric_limits<f32>::max();
    for (usize Cell = 0; Cell < Map.GroundHeightsM.size(); ++Cell) {
        const asset::SeaShoreArrival& Arrival = Levels.front()[Cell];
        if (Map.GroundHeightsM[Cell] >= Description.LowestLevelM && Arrival.BeachSlope > 0.0f) {
            EarliestShoreSec = std::min(EarliestShoreSec, Arrival.TimeSec);
        }
    }
    if (EarliestShoreSec == std::numeric_limits<f32>::max()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "no wave gets to a shore; check wave_direction_xz, the levels and that the terrain reaches into the sea"
        );
    }
    Map.Arrivals.reserve(Map.GroundHeightsM.size() * Levels.size());
    for (const std::vector<asset::SeaShoreArrival>& Level : Levels) {
        for (asset::SeaShoreArrival Arrival : Level) {
            Arrival.TimeSec -= EarliestShoreSec;
            Map.Arrivals.push_back(Arrival);
        }
    }
    return Map;
}

core::Result<SeaShoreCookSummary> CookSeaShoreFile(
    std::string_view InputPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const SeaShoreCookOptions& Options
) {
    const std::filesystem::path InPath = Utf8ToPath(InputPhysicalPath);
    const std::string FileName = PathToUtf8(InPath.filename());
    SeaShoreCookSummary Summary{
        .LogicalKey = Options.LogicalKey.empty()
            ? "engine://water/" + FileName.substr(0, FileName.size() - core::SeaShoreFileSuffix.size())
            : Options.LogicalKey,
    };
    if (!HasContentRoot(Summary.LogicalKey)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Summary.LogicalKey));
    }
    const core::Result<std::vector<u8>> Text = platform::ReadFileBytes(InPath);
    if (!Text) {
        return core::Fail(Text.error());
    }
    const core::Result<SeaShoreDescription> Description = ParseSeaShoreDescription(core::AsText(*Text));
    if (!Description) {
        return core::Fail(Description.error());
    }
    core::JobSystem Jobs;
    Jobs.Initialize();
    const std::filesystem::path OutputDirectory = Utf8ToPath(OutputCookedPhysicalDirectory);
    const core::Result<CookedTerrain> Terrain = LoadCookedTerrain(OutputDirectory, Description->Terrain, Jobs);
    if (!Terrain) {
        return core::Fail(Terrain.error());
    }
    const core::Result<asset::SeaShoreMap> Map = BakeSeaShore(*Description, Terrain->Triangles, Jobs);
    if (!Map) {
        return core::Fail(Map.error());
    }
    const std::string Source = std::format("sea shore {}\n{}{}", BakeVersion, core::AsText(*Text), Terrain->Identity);
    const core::Result<asset::SerializedAssetContainer> Container =
        PackSeaShoreMap(*Map, asset::ComputeContentHash128(core::TextBytes(Source)));
    if (!Container) {
        return core::Fail(Container.error());
    }
    const core::Result<CookedFile> Written = WriteCookedAsset(
        OutputDirectory,
        Summary.LogicalKey,
        asset::AssetKind::SeaShore,
        Container->ContentHash,
        Container->Bytes,
        Options.ForceRecook
    );
    if (!Written) {
        return core::Fail(Written.error());
    }
    Summary.CookedRelativePath = Written->CookedRelativePath;
    Summary.ManifestPath = Written->ManifestPath;
    Summary.CellCountX = Map->Header.CellCountX;
    Summary.CellCountZ = Map->Header.CellCountZ;
    Summary.LevelCount = Map->Header.LevelCount;
    return Summary;
}

}  // namespace plana::cooker
