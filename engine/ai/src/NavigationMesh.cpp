#include "plana/ai/NavigationMesh.h"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <array>
#include <cmath>
#include <format>
#include <numeric>

namespace plana::ai {

namespace {

// The flag every walkable polygon carries, so the default query filter takes it.
constexpr u16 WalkableFlag = 1;
// Recast's usual region and detail settings (RecastDemo's solo mesh), in cells and cell sizes.
constexpr i32 MinRegionCells = 8 * 8;
constexpr i32 MergeRegionCells = 20 * 20;
constexpr f32 MaxEdgeLengthM = 12.0f;
constexpr f32 MaxSimplificationErrorCells = 1.3f;
constexpr i32 MaxVerticesPerPolygon = 6;
constexpr f32 DetailSampleDistanceCells = 6.0f;
constexpr f32 DetailSampleMaxErrorCells = 1.0f;
// The longest corridor of polygons and of corners a path query keeps.
constexpr i32 MaxPathPolygons = 512;
constexpr i32 MaxPathCorners = 512;
constexpr i32 MaxQueryNodes = 4096;
// Samples across the floor per walker radius (NavigationMeshConfig).
constexpr i32 RadiusCells = 3;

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

std::array<f32, 3> ToArray(const core::Vec3& Value) {
    return {Value.x, Value.y, Value.z};
}

core::Vec3 FromArray(const f32* Value) {
    return {Value[0], Value[1], Value[2]};
}

// The polygon mesh of the walkable surfaces among the triangles (Recast's solo mesh steps).
core::Result<std::pair<PolyMeshPointer, PolyMeshDetailPointer>> BuildPolygons(
    std::span<const core::Vec3> Triangles,
    const NavigationMeshConfig& Config
) {
    const auto VertexCount = static_cast<i32>(Triangles.size());
    const i32 TriangleCount = VertexCount / 3;
    const f32* Vertices = &Triangles[0].x;
    std::vector<i32> Indices(Triangles.size());
    std::ranges::iota(Indices, 0);

    rcConfig Settings{};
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
    rcCalcGridSize(Settings.bmin, Settings.bmax, Settings.cs, &Settings.width, &Settings.height);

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

    const CompactHeightfieldPointer Compact(rcAllocCompactHeightfield());
    if (!rcBuildCompactHeightfield(&Context, Settings.walkableHeight, Settings.walkableClimb, *Heightfield, *Compact) ||
        !rcErodeWalkableArea(&Context, Settings.walkableRadius, *Compact) ||
        !rcBuildDistanceField(&Context, *Compact) ||
        !rcBuildRegions(&Context, *Compact, 0, Settings.minRegionArea, Settings.mergeRegionArea)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the walkable regions could not be found");
    }
    const ContourSetPointer Contours(rcAllocContourSet());
    PolyMeshPointer Polygons(rcAllocPolyMesh());
    PolyMeshDetailPointer Detail(rcAllocPolyMeshDetail());
    if (!rcBuildContours(&Context, *Compact, Settings.maxSimplificationError, Settings.maxEdgeLen, *Contours) ||
        !rcBuildPolyMesh(&Context, *Contours, Settings.maxVertsPerPoly, *Polygons) ||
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
    if (Polygons->npolys == 0) {
        return core::Fail(core::ErrorCode::InvalidData, "navigation mesh: nothing among the triangles is walkable");
    }
    return std::pair{std::move(Polygons), std::move(Detail)};
}

}  // namespace

struct NavigationMesh::Impl {
    NavigationMeshConfig Config;
    DetourMeshPointer Mesh;
    DetourQueryPointer Query;
    dtQueryFilter Filter;
    u32 PolygonCount = 0;

    // The half size of the box a query point is matched to the mesh within.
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

core::Result<NavigationMesh> NavigationMesh::Build(
    std::span<const core::Vec3> Triangles,
    const NavigationMeshConfig& Config
) {
    if (Triangles.size() < 3 || Triangles.size() % 3 != 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("navigation mesh: {} positions are not whole triangles", Triangles.size())
        );
    }
    core::Result<std::pair<PolyMeshPointer, PolyMeshDetailPointer>> Built = BuildPolygons(Triangles, Config);
    if (!Built) {
        return core::Fail(Built.error());
    }
    rcPolyMesh& Polygons = *Built->first;
    const rcPolyMeshDetail& Detail = *Built->second;
    for (i32 Index = 0; Index < Polygons.npolys; ++Index) {
        Polygons.flags[Index] = Polygons.areas[Index] == RC_WALKABLE_AREA ? WalkableFlag : 0;
    }

    dtNavMeshCreateParams Params{};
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
    Params.walkableHeight = Config.AgentHeightM;
    Params.walkableRadius = Config.AgentRadiusM;
    Params.walkableClimb = Config.AgentClimbM;
    rcVcopy(Params.bmin, Polygons.bmin);
    rcVcopy(Params.bmax, Polygons.bmax);
    Params.cs = CellSizeOf(Config);
    Params.ch = Config.CellHeightM;
    Params.buildBvTree = true;
    u8* Data = nullptr;
    i32 DataSize = 0;
    if (!dtCreateNavMeshData(&Params, &Data, &DataSize)) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the Detour data could not be made");
    }

    auto Self = std::make_unique<Impl>();
    Self->Config = Config;
    Self->PolygonCount = static_cast<u32>(Polygons.npolys);
    Self->Mesh.reset(dtAllocNavMesh());
    if (dtStatusFailed(Self->Mesh->init(Data, DataSize, DT_TILE_FREE_DATA))) {
        dtFree(Data);
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the Detour mesh could not be made");
    }
    Self->Query.reset(dtAllocNavMeshQuery());
    if (dtStatusFailed(Self->Query->init(Self->Mesh.get(), MaxQueryNodes))) {
        return core::Fail(core::ErrorCode::Internal, "navigation mesh: the Detour query could not be made");
    }
    return NavigationMesh(std::move(Self));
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
        // No way through, or only part of the way (Detour then ends at the closest polygon it reached).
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
        Path.push_back(FromArray(&Corners[static_cast<usize>(Corner) * 3]));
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

u32 NavigationMesh::GetPolygonCount() const noexcept {
    return Self->PolygonCount;
}

}  // namespace plana::ai
