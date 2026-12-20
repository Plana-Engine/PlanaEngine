#include "plana/navigation/NavigationMesh.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <DetourTileCacheBuilder.h>
#include <Recast.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <numeric>
#include <utility>

#include "plana/core/ByteIo.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Uuid.h"

namespace plana::navigation {

namespace {

constexpr u16 WalkableFlag = 1;
// Recast's usual region and detail settings (RecastDemo's solo mesh), in cells and cell sizes.
constexpr i32 MinRegionCells = 8 * 8;
constexpr i32 MergeRegionCells = 20 * 20;
constexpr f32 MaxEdgeLengthM = 12.0f;
constexpr f32 MaxSimplificationErrorCells = 1.3f;
constexpr i32 MaxVerticesPerPolygon = 6;
constexpr f32 DetailSampleDistanceCells = 6.0f;
constexpr f32 DetailSampleMaxErrorCells = 1.0f;
constexpr i32 MaxPathPolygons = 512;
constexpr i32 MaxPathCorners = 512;
constexpr i32 MaxQueryNodes = 4096;
// Recast's advice for indoor levels: three cells per walker radius, so erosion keeps exactly the radius.
constexpr i32 RadiusCells = 3;
// A path corner closer than this to the line between its neighbours (seen from above) is no turn. Detour keeps the
// tile corner a straight path passes through, on one side of a seam or the other as rounding picks.
constexpr f32 StraightCornerToleranceM = 0.001f;

template <typename T, void (*Free)(T*)>
struct RecastDeleter {
    void operator()(T* Pointer) const {
        Free(Pointer);
    }
};
template <typename T, void (*Free)(T*)>
using RecastPointer = std::unique_ptr<T, RecastDeleter<T, Free>>;

using HeightfieldPointer = RecastPointer<rcHeightfield, &rcFreeHeightField>;
using CompactHeightfieldPointer = RecastPointer<rcCompactHeightfield, &rcFreeCompactHeightfield>;
using ContourSetPointer = RecastPointer<rcContourSet, &rcFreeContourSet>;
using PolyMeshPointer = RecastPointer<rcPolyMesh, &rcFreePolyMesh>;
using PolyMeshDetailPointer = RecastPointer<rcPolyMeshDetail, &rcFreePolyMeshDetail>;
using DetourMeshPointer = RecastPointer<dtNavMesh, &dtFreeNavMesh>;
using DetourQueryPointer = RecastPointer<dtNavMeshQuery, &dtFreeNavMeshQuery>;

f32 CellSizeOf(const NavigationMeshConfig& Config) {
    return Config.AgentRadiusM / static_cast<f32>(RadiusCells);
}

bool IsStraightThrough(const core::Vec3& Before, const core::Vec3& Corner, const core::Vec3& After) {
    const core::Vec2 Span{After.x - Before.x, After.z - Before.z};
    const core::Vec2 Offset{Corner.x - Before.x, Corner.z - Before.z};
    const f32 ParallelogramArea = (Span.x * Offset.y) - (Span.y * Offset.x);
    return std::abs(ParallelogramArea) <= StraightCornerToleranceM * glm::length(Span);
}

std::array<f32, 3> ToArray(const core::Vec3& Value) {
    return {Value.x, Value.y, Value.z};
}

core::Vec3 FromArray(const f32* Value) {
    return {Value[0], Value[1], Value[2]};
}

using TileKey = std::pair<i32, i32>;
constexpr i32 BorderCells = RadiusCells + 3;
// Reserve at least eight polygon bits and ten salt bits in Detour's 32-bit references.
constexpr usize MaxTileSlots = 1u << 14;

struct TileData {
    std::vector<u8> Data;
    i32 PolygonCount = 0;
};
// Store only unmodified floor samples. Transient boxes and their resulting polygons are never cooked.
struct LayerDescription {
    std::array<f32, 3> Low;
    std::array<f32, 3> High;
};
struct HeightLayer {
    LayerDescription Bounds{};
    std::vector<u8> Samples;  // heights, area ids and neighbour connections in three equal planes
};
using HeightLayers = std::vector<HeightLayer>;

struct Tile {
    std::vector<core::Vec3> Triangles;
    TileData Static;
    std::shared_ptr<const HeightLayers> CookedLayers;
};
struct CarvedTile {
    std::shared_ptr<const HeightLayers> Layers;
    std::vector<NavigationObstacle> Boxes;
    std::vector<TileData> Results;
};
using Tiles = std::map<TileKey, std::shared_ptr<Tile>>;

core::Result<Tiles> Partition(std::span<const core::Vec3> Triangles, const NavigationMeshConfig& Config) {
    Tiles Grid;
    const f32 Size = CellSizeOf(Config) * static_cast<f32>(Config.TileSizeCells);
    const f32 Border = CellSizeOf(Config) * BorderCells;
    // Include the halo consumed by erosion and contour clipping on both sides of a seam.
    for (usize Index = 0; Index < Triangles.size(); Index += 3) {
        const auto Face = Triangles.subspan(Index, 3);
        const core::Vec3 Low = glm::min(Face[0], glm::min(Face[1], Face[2])) - Border;
        const core::Vec3 High = glm::max(Face[0], glm::max(Face[1], Face[2])) + Border;
        constexpr f32 CoordinateLimit = 1000000.0f;
        const auto InRange = [Size](f32 Value) {
            return std::abs(Value / Size) < CoordinateLimit;
        };
        if (!InRange(Low.x) || !InRange(High.x) || !InRange(Low.z) || !InRange(High.z)) {
            return core::Fail(core::ErrorCode::Unsupported, "navigation mesh: tile coordinate out of range");
        }
        const auto TileIndex = [Size](f32 Value) {
            return static_cast<i32>(std::floor(Value / Size));
        };
        for (i32 Z = TileIndex(Low.z); Z <= TileIndex(High.z); ++Z) {
            for (i32 X = TileIndex(Low.x); X <= TileIndex(High.x); ++X) {
                auto& Entry = Grid[{X, Z}];
                if (!Entry) {
                    if (Grid.size() > MaxTileSlots) {
                        return core::Fail(core::ErrorCode::Unsupported, "navigation mesh: too many tiles");
                    }
                    Entry = std::make_shared<Tile>();
                }
                Entry->Triangles.insert(Entry->Triangles.end(), Face.begin(), Face.end());
            }
        }
    }
    return Grid;
}

core::Result<CompactHeightfieldPointer> Rasterize(
    std::span<const core::Vec3> Triangles,
    const NavigationMeshConfig& Config,
    TileKey Key,
    rcConfig& Settings
) {
    const auto VertexCount = static_cast<i32>(Triangles.size());
    const i32 TriangleCount = VertexCount / 3;
    const f32* Vertices = &Triangles[0].x;
    std::vector<i32> Indices(Triangles.size());
    std::ranges::iota(Indices, 0);

    Settings.cs = CellSizeOf(Config);
    Settings.ch = Config.CellHeightM;
    Settings.walkableSlopeAngle = Config.MaxSlope.Value;
    Settings.walkableHeight = static_cast<i32>(std::ceil(Config.AgentHeightM / Config.CellHeightM));
    Settings.walkableClimb = static_cast<i32>(std::floor(Config.AgentClimbM / Config.CellHeightM));
    Settings.walkableRadius = RadiusCells;
    Settings.maxEdgeLen = static_cast<i32>(MaxEdgeLengthM / Settings.cs);
    Settings.maxSimplificationError = MaxSimplificationErrorCells;
    Settings.minRegionArea = MinRegionCells;
    Settings.mergeRegionArea = MergeRegionCells;
    Settings.maxVertsPerPoly = MaxVerticesPerPolygon;
    Settings.detailSampleDist = DetailSampleDistanceCells * Settings.cs;
    Settings.detailSampleMaxError = DetailSampleMaxErrorCells * Config.CellHeightM;
    rcCalcBounds(Vertices, VertexCount, Settings.bmin, Settings.bmax);
    Settings.tileSize = Config.TileSizeCells;
    Settings.borderSize = BorderCells;
    Settings.width = Settings.height = Settings.tileSize + 2 * BorderCells;
    Settings.bmin[1] = std::floor(Settings.bmin[1] / Settings.ch) * Settings.ch;
    const f32 Size = Settings.cs * static_cast<f32>(Settings.tileSize);
    const f32 Border = BorderCells * Settings.cs;
    Settings.bmin[0] = static_cast<f32>(Key.first) * Size - Border;
    Settings.bmin[2] = static_cast<f32>(Key.second) * Size - Border;
    Settings.bmax[0] = static_cast<f32>(Key.first + 1) * Size + Border;
    Settings.bmax[2] = static_cast<f32>(Key.second + 1) * Size + Border;

    rcContext Context(false);
    const HeightfieldPointer Heightfield(rcAllocHeightfield());
    if (!rcCreateHeightfield(
            &Context,
            *Heightfield,
            Settings.width,
            Settings.height,
            Settings.bmin,
            Settings.bmax,
            Settings.cs,
            Settings.ch
        )) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the heightfield could not be made");
    }
    std::vector<u8> Areas(static_cast<usize>(TriangleCount), RC_NULL_AREA);
    rcMarkWalkableTriangles(
        &Context,
        Settings.walkableSlopeAngle,
        Vertices,
        VertexCount,
        Indices.data(),
        TriangleCount,
        Areas.data()
    );
    if (!rcRasterizeTriangles(
            &Context,
            Vertices,
            VertexCount,
            Indices.data(),
            Areas.data(),
            TriangleCount,
            *Heightfield,
            Settings.walkableClimb
        )) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the triangles could not be rasterized");
    }
    rcFilterLowHangingWalkableObstacles(&Context, Settings.walkableClimb, *Heightfield);
    rcFilterLedgeSpans(&Context, Settings.walkableHeight, Settings.walkableClimb, *Heightfield);
    rcFilterWalkableLowHeightSpans(&Context, Settings.walkableHeight, *Heightfield);

    CompactHeightfieldPointer Compact(rcAllocCompactHeightfield());
    if (!rcBuildCompactHeightfield(&Context, Settings.walkableHeight, Settings.walkableClimb, *Heightfield, *Compact) ||
        !rcErodeWalkableArea(&Context, Settings.walkableRadius, *Compact)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: compact heightfield failed");
    }
    return Compact;
}

core::Result<std::pair<PolyMeshPointer, PolyMeshDetailPointer>> BuildPolygons(
    const CompactHeightfieldPointer& Compact,
    const rcConfig& Settings
) {
    rcContext Context(false);
    if (!rcBuildDistanceField(&Context, *Compact) ||
        !rcBuildRegions(&Context, *Compact, Settings.borderSize, Settings.minRegionArea, Settings.mergeRegionArea)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the walkable regions could not be found");
    }
    const ContourSetPointer Contours(rcAllocContourSet());
    PolyMeshPointer Polygons(rcAllocPolyMesh());
    PolyMeshDetailPointer Detail(rcAllocPolyMeshDetail());
    if (!rcBuildContours(&Context, *Compact, Settings.maxSimplificationError, Settings.maxEdgeLen, *Contours) ||
        !rcBuildPolyMesh(&Context, *Contours, Settings.maxVertsPerPoly, *Polygons)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: tile polygons could not be made");
    }
    if (Polygons->npolys != 0 &&
        !rcBuildPolyMeshDetail(
            &Context,
            *Polygons,
            *Compact,
            Settings.detailSampleDist,
            Settings.detailSampleMaxError,
            *Detail
        )) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the polygons could not be made");
    }
    return std::pair{std::move(Polygons), std::move(Detail)};
}

}  // namespace

struct NavigationMesh::Impl {
    NavigationMeshConfig Config;
    DetourMeshPointer Mesh;
    DetourQueryPointer Query;
    dtQueryFilter Filter;
    Tiles Grid;
    std::vector<NavigationObstacle> Obstacles;
    std::map<TileKey, std::shared_ptr<CarvedTile>> Carved;
    u32 TileCount = 0;
    u32 RebuiltTileCount = 0;
    u32 PolygonCount = 0;

    [[nodiscard]] core::Result<void> Open();

    [[nodiscard]] std::array<f32, 3> SearchHalfExtents() const {
        return {Config.AgentRadiusM * 2.0f, Config.AgentHeightM, Config.AgentRadiusM * 2.0f};
    }

    [[nodiscard]] std::optional<std::pair<dtPolyRef, std::array<f32, 3>>> FindNearest(const core::Vec3& Point) const {
        const std::array<f32, 3> Center = ToArray(Point);
        const std::array<f32, 3> HalfExtents = SearchHalfExtents();
        dtPolyRef Polygon = 0;
        std::array<f32, 3> Nearest{};
        if (dtStatusFailed(
                Query->findNearestPoly(Center.data(), HalfExtents.data(), &Filter, &Polygon, Nearest.data())
            ) ||
            Polygon == 0) {
            return std::nullopt;
        }
        return std::pair{Polygon, Nearest};
    }
};

NavigationMesh::NavigationMesh(std::unique_ptr<Impl> InSelf)
    : Self(std::move(InSelf)) {}

NavigationMesh::NavigationMesh(NavigationMesh&& Other) noexcept = default;
NavigationMesh& NavigationMesh::operator=(NavigationMesh&& Other) noexcept = default;
NavigationMesh::~NavigationMesh() = default;

namespace {
core::Result<void> Encode(dtNavMeshCreateParams& Params, const NavigationMeshConfig& Config, TileData& Target) {
    Params.walkableHeight = Config.AgentHeightM;
    Params.walkableRadius = Config.AgentRadiusM;
    Params.walkableClimb = Config.AgentClimbM;
    Params.cs = CellSizeOf(Config);
    Params.ch = Config.CellHeightM;
    Params.buildBvTree = true;
    u8* Data = nullptr;
    i32 DataSize = 0;
    if (!dtCreateNavMeshData(&Params, &Data, &DataSize)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the Detour data could not be made");
    }

    Target.PolygonCount = Params.polyCount;
    Target.Data.assign(Data, Data + DataSize);
    dtFree(Data);
    return {};
}

core::Result<std::shared_ptr<const HeightLayers>> MakeLayers(
    TileKey Key,
    const Tile& Source,
    const NavigationMeshConfig& Config
) {
    if (std::cmp_greater(Config.TileSizeCells, std::numeric_limits<u8>::max())) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "navigation obstacle layers require tiles of at most 255 cells"
        );
    }
    rcConfig Settings{};
    auto Compact = Rasterize(Source.Triangles, Config, Key, Settings);
    if (!Compact) {
        return core::Fail(Compact.error());
    }
    rcContext Context(false);
    std::shared_ptr<rcHeightfieldLayerSet> Layers(rcAllocHeightfieldLayerSet(), rcFreeHeightfieldLayerSet);
    if (!Layers ||
        !rcBuildHeightfieldLayers(&Context, **Compact, Settings.borderSize, Settings.walkableHeight, *Layers)) {
        return core::Fail(core::ErrorCode::Internal, "navigation height layers failed");
    }
    auto Saved = std::make_shared<HeightLayers>();
    for (i32 Index = 0; Index < Layers->nlayers; ++Index) {
        const auto& Layer = Layers->layers[Index];
        const usize Count = static_cast<usize>(Layer.width) * static_cast<usize>(Layer.height);
        auto& Item = Saved->emplace_back();
        rcVcopy(Item.Bounds.Low.data(), Layer.bmin);
        rcVcopy(Item.Bounds.High.data(), Layer.bmax);
        Item.Samples.reserve(Count * 3);
        for (const u8* Plane : {Layer.heights, Layer.areas, Layer.cons}) {
            Item.Samples.insert(Item.Samples.end(), Plane, Plane + Count);
        }
    }
    return std::shared_ptr<const HeightLayers>(std::move(Saved));
}

core::Result<void> CarveLayer(TileKey Key, i32 Index, const NavigationMeshConfig& Config, CarvedTile& TileResult) {
    const auto& Source = (*TileResult.Layers)[static_cast<usize>(Index)];
    dtTileCacheLayerHeader Header{};
    Header.width = Header.height = static_cast<u8>(Config.TileSizeCells);
    const usize Count = Source.Samples.size() / 3;
    auto Samples = Source.Samples;
    std::vector<u8> Regions(Count);
    dtTileCacheLayer Layer{};
    Layer.header = &Header;
    Layer.heights = Samples.data();
    Layer.areas = Samples.data() + Count;
    Layer.cons = Samples.data() + 2 * Count;
    Layer.regs = Regions.data();
    for (const auto& Box : TileResult.Boxes) {
        const auto Low = ToArray(Box.Center - Box.HalfExtents);
        const auto High = ToArray(Box.Center + Box.HalfExtents);
        if (dtStatusFailed(dtMarkBoxArea(
                Layer,
                Source.Bounds.Low.data(),
                CellSizeOf(Config),
                Config.CellHeightM,
                Low.data(),
                High.data(),
                DT_TILECACHE_NULL_AREA
            ))) {
            return core::Fail(core::ErrorCode::Internal, "navigation obstacle marking failed");
        }
    }
    dtTileCacheAlloc Allocator;
    const auto FreeContours = [&](dtTileCacheContourSet* Value) {
        dtFreeTileCacheContourSet(&Allocator, Value);
    };
    const auto FreeMesh = [&](dtTileCachePolyMesh* Value) {
        dtFreeTileCachePolyMesh(&Allocator, Value);
    };
    std::unique_ptr<dtTileCacheContourSet, decltype(FreeContours)> Contours(
        dtAllocTileCacheContourSet(&Allocator),
        FreeContours
    );
    std::unique_ptr<dtTileCachePolyMesh, decltype(FreeMesh)> Polygons(dtAllocTileCachePolyMesh(&Allocator), FreeMesh);
    const auto Climb = static_cast<i32>(Config.AgentClimbM / Config.CellHeightM);
    if (!Contours || !Polygons || dtStatusFailed(dtBuildTileCacheRegions(&Allocator, Layer, Climb)) ||
        dtStatusFailed(dtBuildTileCacheContours(&Allocator, Layer, Climb, MaxSimplificationErrorCells, *Contours)) ||
        dtStatusFailed(dtBuildTileCachePolyMesh(&Allocator, *Contours, *Polygons))) {
        return core::Fail(core::ErrorCode::Internal, "navigation obstacle contours failed");
    }
    if (Polygons->npolys == 0) {
        return {};
    }
    std::fill_n(Polygons->flags, Polygons->npolys, WalkableFlag);
    dtNavMeshCreateParams Params{};
    Params.tileX = Key.first;
    Params.tileY = Key.second;
    Params.tileLayer = Index;
    Params.verts = Polygons->verts;
    Params.vertCount = Polygons->nverts;
    Params.polys = Polygons->polys;
    Params.polyAreas = Polygons->areas;
    Params.polyFlags = Polygons->flags;
    Params.polyCount = Polygons->npolys;
    Params.nvp = Polygons->nvp;
    rcVcopy(Params.bmin, Source.Bounds.Low.data());
    rcVcopy(Params.bmax, Source.Bounds.High.data());
    return Encode(Params, Config, TileResult.Results.emplace_back());
}

std::vector<NavigationObstacle> BoxesAt(
    TileKey Key,
    const NavigationMeshConfig& Config,
    std::span<const NavigationObstacle> Boxes
) {
    const f32 Width = CellSizeOf(Config) * static_cast<f32>(Config.TileSizeCells);
    const f32 X = static_cast<f32>(Key.first) * Width;
    const f32 Z = static_cast<f32>(Key.second) * Width;
    std::vector<NavigationObstacle> Found;
    for (auto Box : Boxes) {
        const f32 HalfHeight = Config.AgentHeightM * 0.5f;
        Box.Center.y -= HalfHeight;
        Box.HalfExtents += core::Vec3{Config.AgentRadiusM, HalfHeight, Config.AgentRadiusM};
        const core::Vec3 Low = Box.Center - Box.HalfExtents;
        const core::Vec3 High = Box.Center + Box.HalfExtents;
        if (High.x >= X && Low.x <= X + Width && High.z >= Z && Low.z <= Z + Width) {
            Found.push_back(Box);
        }
    }
    return Found;
}

core::Result<void> BakeTile(TileKey Key, Tile& Target, const NavigationMeshConfig& Config) {
    rcConfig Settings{};
    auto Compact = Rasterize(Target.Triangles, Config, Key, Settings);
    if (!Compact) {
        return core::Fail(Compact.error());
    }
    auto Built = BuildPolygons(*Compact, Settings);
    if (!Built) {
        return core::Fail(Built.error());
    }
    rcPolyMesh& Polygons = *Built->first;
    if (Polygons.npolys == 0) {
        return {};
    }
    const rcPolyMeshDetail& Detail = *Built->second;
    for (i32 Index = 0; Index < Polygons.npolys; ++Index) {
        Polygons.flags[Index] = Polygons.areas[Index] == RC_WALKABLE_AREA ? WalkableFlag : 0;
    }

    dtNavMeshCreateParams Params{};
    Params.tileX = Key.first;
    Params.tileY = Key.second;
    Params.verts = Polygons.verts;
    Params.vertCount = Polygons.nverts;
    Params.polys = Polygons.polys;
    Params.polyAreas = Polygons.areas;
    Params.polyFlags = Polygons.flags;
    Params.polyCount = Polygons.npolys;
    Params.nvp = Polygons.nvp;
    Params.detailMeshes = Detail.meshes;
    Params.detailVerts = Detail.verts;
    Params.detailVertsCount = Detail.nverts;
    Params.detailTris = Detail.tris;
    Params.detailTriCount = Detail.ntris;
    rcVcopy(Params.bmin, Polygons.bmin);
    rcVcopy(Params.bmax, Polygons.bmax);
    return Encode(Params, Config, Target.Static);
}

// The archive is a disposable cache of native Detour tiles. Bump for changes to the rasterizer or tile layout.
constexpr u32 BakeVersion = 2;
struct BakeHeader {
    u32 Magic = 0x56414e50;
    u32 Version = BakeVersion;
    i32 DetourVersion = DT_NAVMESH_VERSION;
    NavigationMeshConfig Config;
    bool operator==(const BakeHeader&) const = default;
};
struct TileDescription {
    u64 GeometryHash;
    i32 X;
    i32 Z;
    u64 Size;
    u64 LayerCount;
};

u64 Fingerprint(std::span<const u8> Bytes) {
    return core::HashString64(core::AsText(Bytes));
}

void Append(std::vector<u8>& Out, std::span<const u8> Bytes) {
    Out.insert(Out.end(), Bytes.begin(), Bytes.end());
}

bool RestoreTile(TileKey Key, Tile& Target, std::span<const u8> Data) {
    if (!Data.empty()) {
        const auto Header = core::ReadPod<dtMeshHeader>(Data);
        if (!Header || Header->magic != DT_NAVMESH_MAGIC || Header->version != DT_NAVMESH_VERSION ||
            Header->x != Key.first || Header->y != Key.second || Header->layer != 0 || Header->polyCount <= 0 ||
            Data.size() > static_cast<usize>(std::numeric_limits<i32>::max())) {
            return false;
        }
        Target.Static.PolygonCount = Header->polyCount;
        Target.Static.Data.assign(Data.begin(), Data.end());
    }
    return true;
}

bool ReadLayers(std::span<const u8>& Bytes, u64 Count, const NavigationMeshConfig& Config, Tile* Target) {
    if (Count == 0) {
        return true;
    }
    const auto Side = static_cast<usize>(Config.TileSizeCells);
    const usize Size = Side * Side * 3;
    if (Side > std::numeric_limits<u8>::max() || Count > Bytes.size() / (sizeof(LayerDescription) + Size) ||
        Count > MaxTileSlots) {
        return false;
    }
    if (Target == nullptr) {
        Bytes = Bytes.subspan(Count * (sizeof(LayerDescription) + Size));
        return true;
    }
    auto Layers = std::make_shared<HeightLayers>();
    for (u64 Index = 0; Index < Count; ++Index) {
        const auto Description = core::ReadPod<LayerDescription>(Bytes);
        if (!Description) {
            return false;
        }
        Bytes = Bytes.subspan(sizeof(LayerDescription));
        auto& Item = Layers->emplace_back();
        Item.Bounds = *Description;
        const auto PlaneData = Bytes.first(Size);
        Item.Samples.assign(PlaneData.begin(), PlaneData.end());
        Bytes = Bytes.subspan(Size);
    }
    Target->CookedLayers = std::move(Layers);
    return true;
}

Tiles Restore(std::span<const u8> Bytes, const NavigationMeshConfig& Config, const Tiles& Grid) {
    const auto Checksum = core::ReadPod<u64>(Bytes);
    if (!Checksum) {
        return {};
    }
    Bytes = Bytes.subspan(sizeof(u64));
    const auto Header = core::ReadPod<BakeHeader>(Bytes);
    if (!Header || *Header != BakeHeader{.Config = Config} || Fingerprint(Bytes) != *Checksum) {
        return {};
    }
    Bytes = Bytes.subspan(sizeof(BakeHeader));
    Tiles Saved;
    while (!Bytes.empty()) {
        const auto Record = core::ReadPod<TileDescription>(Bytes);
        if (!Record || Record->Size > Bytes.size() - sizeof(TileDescription)) {
            return {};
        }
        Bytes = Bytes.subspan(sizeof(TileDescription));
        const TileKey Key{Record->X, Record->Z};
        Tile* Restored = nullptr;
        const auto Found = Grid.find(Key);
        if (Found != Grid.end() && Fingerprint(core::BytesOfArray(Found->second->Triangles)) == Record->GeometryHash) {
            auto Entry = std::make_shared<Tile>();
            if (!RestoreTile(Key, *Entry, Bytes.first(Record->Size))) {
                return {};
            }
            if (!Saved.emplace(Key, Entry).second) {
                return {};
            }
            Restored = Entry.get();
        }
        Bytes = Bytes.subspan(Record->Size);
        if (!ReadLayers(Bytes, Record->LayerCount, Config, Restored)) {
            return {};
        }
    }
    return Saved;
}

core::Result<u32> BakeChanges(
    Tiles& Grid,
    const Tiles* Previous,
    const NavigationMeshConfig& Config,
    core::JobSystem* Jobs
) {
    std::vector<std::pair<TileKey, Tile*>> Dirty;
    for (auto& [Key, Entry] : Grid) {
        if (Previous != nullptr) {
            const auto Old = Previous->find(Key);
            if (Old != Previous->end() && (Old->second == Entry || Old->second->Triangles == Entry->Triangles)) {
                Entry = Old->second;
                continue;
            }
        }
        Dirty.emplace_back(Key, Entry.get());
    }
    const auto Count = static_cast<u32>(Dirty.size());
    std::vector<std::optional<core::Error>> Errors(Count);
    const auto Bake = [&](u32 Index) {
        const auto& [Key, Entry] = Dirty[Index];
        if (auto Result = BakeTile(Key, *Entry, Config); !Result) {
            Errors[Index] = Result.error();
        }
    };
    if (Jobs != nullptr && Count > 1) {
        const core::JobHandle Work = Jobs->DispatchBatch(Count, Bake);
        if (!Work.IsValid()) {
            return core::Fail(core::ErrorCode::Cancelled, "navigation tile jobs rejected");
        }
        Jobs->Wait(Work);
    } else {
        for (u32 Index = 0; Index < Count; ++Index) {
            Bake(Index);
        }
    }
    for (const auto& Error : Errors) {
        if (Error) {
            return core::Fail(*Error);
        }
    }
    return Count;
}
}  // namespace

core::Result<void> NavigationMesh::Impl::Open() {
    dtNavMeshParams Params{};
    Params.tileWidth = Params.tileHeight = CellSizeOf(Config) * static_cast<f32>(Config.TileSizeCells);
    std::vector<const TileData*> Active;
    for (const auto& [Key, Entry] : Grid) {
        if (const auto Found = Carved.find(Key); Found != Carved.end()) {
            for (const auto& Result : Found->second->Results) {
                Active.push_back(&Result);
            }
        } else if (Entry->Static.PolygonCount > 0) {
            Active.push_back(&Entry->Static);
        }
    }
    if (Active.empty() && Carved.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "navigation mesh: nothing among the triangles is walkable");
    }
    if (Active.size() > MaxTileSlots) {
        return core::Fail(core::ErrorCode::Unsupported, "navigation mesh: too many layers");
    }
    for (const auto* Entry : Active) {
        ++Params.maxTiles;
        Params.maxPolys = std::max(Params.maxPolys, Entry->PolygonCount);
        PolygonCount += static_cast<u32>(Entry->PolygonCount);
    }
    TileCount = static_cast<u32>(Params.maxTiles);
    // A completely covered floor is a valid mesh with no paths. Keep its static tiles for obstacle removal.
    Params.maxTiles = std::max(1, Params.maxTiles);
    Params.maxPolys = std::max(1, Params.maxPolys);
    Mesh.reset(dtAllocNavMesh());
    if (dtStatusFailed(Mesh->init(&Params))) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: Detour tile grid initialization failed");
    }
    // Detour mutates links in place. Each generation owns its copy, including for reused tiles.
    for (const auto* Entry : Active) {
        const usize Size = Entry->Data.size();
        auto* Bytes = static_cast<u8*>(dtAlloc(Size, DT_ALLOC_PERM));
        if (Bytes == nullptr) {
            return core::Fail(core::ErrorCode::Internal, "navigation mesh: tile allocation failed");
        }
        std::memcpy(Bytes, Entry->Data.data(), Size);
        if (dtStatusFailed(Mesh->addTile(Bytes, static_cast<i32>(Size), DT_TILE_FREE_DATA, 0, nullptr))) {
            dtFree(Bytes);
            return core::Fail(core::ErrorCode::Internal, "navigation mesh: Detour tile insertion failed");
        }
    }
    Query.reset(dtAllocNavMeshQuery());
    if (dtStatusFailed(Query->init(Mesh.get(), MaxQueryNodes))) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the Detour query could not be made");
    }
    return {};
}

core::Result<NavigationMesh> NavigationMesh::Build(
    std::span<const core::Vec3> Triangles,
    const NavigationMeshConfig& Config,
    core::JobSystem* Jobs,
    const NavigationMesh* Previous,
    std::span<const u8> Cooked
) {
    if (Triangles.empty() || Triangles.size() % 3 != 0 || Config.TileSizeCells < 16 || Config.TileSizeCells > 1024 ||
        !(Config.AgentRadiusM > 0) || !(Config.CellHeightM > 0)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "navigation mesh: expected whole triangles and valid grid settings"
        );
    }
    auto Grid = Partition(Triangles, Config);
    if (!Grid) {
        return core::Fail(Grid.error());
    }
    const Tiles* Cache = Previous != nullptr && Previous->Self->Config == Config ? &Previous->Self->Grid : nullptr;
    Tiles Saved;
    if (Cache == nullptr && !Cooked.empty()) {
        Saved = Restore(Cooked, Config, *Grid);
        for (auto& [Key, Entry] : Saved) {
            Entry->Triangles = std::move(Grid->at(Key)->Triangles);
            Grid->at(Key) = Entry;
        }
        Cache = &Saved;
    }
    const auto Baked = BakeChanges(*Grid, Cache, Config, Jobs);
    if (!Baked) {
        return core::Fail(Baked.error());
    }
    auto Self = std::make_unique<Impl>();
    Self->Config = Config;
    Self->Grid = std::move(*Grid);
    Self->RebuiltTileCount = *Baked;
    if (auto Opened = Self->Open(); !Opened) {
        return core::Fail(Opened.error());
    }
    return NavigationMesh(std::move(Self));
}

bool NavigationMesh::ReusesStaticTilesOf(const NavigationMesh& Previous) const {
    return Self->Grid == Previous.Self->Grid;
}

bool NavigationMesh::HasObstacles(std::span<const NavigationObstacle> Boxes) const {
    return std::ranges::equal(Self->Obstacles, Boxes);
}

core::Result<NavigationMesh> NavigationMesh::WithObstacles(std::vector<NavigationObstacle> Boxes) const {
    auto Next = std::make_unique<Impl>();
    Next->Config = Self->Config;
    Next->Grid = Self->Grid;
    Next->Obstacles = std::move(Boxes);
    for (const auto& [Key, Entry] : Next->Grid) {
        if (Entry->Static.Data.empty()) {
            continue;
        }
        auto Nearby = BoxesAt(Key, Next->Config, Next->Obstacles);
        const auto Old = Self->Carved.find(Key);
        if (Nearby.empty()) {
            if (Old != Self->Carved.end()) {
                ++Next->RebuiltTileCount;
            }
            continue;
        }
        if (Old != Self->Carved.end() && Old->second->Boxes == Nearby) {
            Next->Carved.emplace(Key, Old->second);
            continue;
        }
        auto Target = std::make_shared<CarvedTile>();
        Target->Boxes = std::move(Nearby);
        if (Old != Self->Carved.end()) {
            Target->Layers = Old->second->Layers;
        } else if (Entry->CookedLayers) {
            Target->Layers = Entry->CookedLayers;
        } else {
            auto Layers = MakeLayers(Key, *Entry, Next->Config);
            if (!Layers) {
                return core::Fail(Layers.error());
            }
            Target->Layers = std::move(*Layers);
        }
        for (i32 Index = 0; std::cmp_less(Index, Target->Layers->size()); ++Index) {
            if (auto Made = CarveLayer(Key, Index, Next->Config, *Target); !Made) {
                return core::Fail(Made.error());
            }
        }
        Next->Carved.emplace(Key, std::move(Target));
        ++Next->RebuiltTileCount;
    }
    if (auto Opened = Next->Open(); !Opened) {
        return core::Fail(Opened.error());
    }
    return NavigationMesh(std::move(Next));
}

std::vector<u8> NavigationMesh::Cook() const {
    std::vector<u8> Bytes(sizeof(u64));
    Append(Bytes, core::BytesOf(BakeHeader{.Config = Self->Config}));
    for (const auto& [Key, Entry] : Self->Grid) {
        const auto Carved = Self->Carved.find(Key);
        const auto& Layers = Carved == Self->Carved.end() ? Entry->CookedLayers : Carved->second->Layers;
        const TileDescription Record{
            .GeometryHash = Fingerprint(core::BytesOfArray(Entry->Triangles)),
            .X = Key.first,
            .Z = Key.second,
            .Size = Entry->Static.Data.size(),
            .LayerCount = Layers ? Layers->size() : 0u
        };
        Append(Bytes, core::BytesOf(Record));
        Append(Bytes, Entry->Static.Data);
        if (Layers) {
            for (const auto& Layer : *Layers) {
                Append(Bytes, core::BytesOf(Layer.Bounds));
                Append(Bytes, Layer.Samples);
            }
        }
    }
    const u64 Checksum = Fingerprint(std::span<const u8>(Bytes).subspan(sizeof(u64)));
    core::WriteBytes(Bytes, 0, core::BytesOf(Checksum));
    return Bytes;
}

std::vector<core::Vec3> NavigationMesh::FindPath(const core::Vec3& From, const core::Vec3& To) const {
    const auto Start = Self->FindNearest(From);
    const auto End = Self->FindNearest(To);
    if (!Start || !End) {
        return {};
    }
    std::array<dtPolyRef, MaxPathPolygons> Corridor{};
    i32 CorridorCount = 0;
    if (dtStatusFailed(Self->Query->findPath(
            Start->first,
            End->first,
            Start->second.data(),
            End->second.data(),
            &Self->Filter,
            Corridor.data(),
            &CorridorCount,
            MaxPathPolygons
        )) ||
        CorridorCount == 0 || Corridor[static_cast<usize>(CorridorCount - 1)] != End->first) {
        return {};
    }
    std::array<f32, static_cast<usize>(MaxPathCorners) * 3> Corners{};
    i32 CornerCount = 0;
    if (dtStatusFailed(Self->Query->findStraightPath(
            Start->second.data(),
            End->second.data(),
            Corridor.data(),
            CorridorCount,
            Corners.data(),
            nullptr,
            nullptr,
            &CornerCount,
            MaxPathCorners
        ))) {
        return {};
    }
    std::vector<core::Vec3> Path;
    Path.reserve(static_cast<usize>(CornerCount));
    for (i32 Corner = 0; Corner < CornerCount; ++Corner) {
        const core::Vec3 Point = FromArray(&Corners[static_cast<usize>(Corner) * 3]);
        if (Path.size() >= 2 && IsStraightThrough(Path[Path.size() - 2], Path.back(), Point)) {
            Path.back() = Point;
        } else {
            Path.push_back(Point);
        }
    }
    return Path;
}

std::optional<core::Vec3> NavigationMesh::FindNearestPoint(const core::Vec3& Point) const {
    const auto Nearest = Self->FindNearest(Point);
    if (!Nearest) {
        return std::nullopt;
    }
    return FromArray(Nearest->second.data());
}

u32 NavigationMesh::GetTileCount() const noexcept {
    return Self->TileCount;
}
u32 NavigationMesh::GetRebuiltTileCount() const noexcept {
    return Self->RebuiltTileCount;
}

u32 NavigationMesh::GetPolygonCount() const noexcept {
    return Self->PolygonCount;
}

}  // namespace plana::navigation
