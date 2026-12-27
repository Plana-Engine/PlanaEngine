#include "plana/runtime/PlacementCheck.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <span>
#include <tuple>
#include <utility>

#include "plana/asset/AssetManager.h"
#include "plana/asset/MeshGeometry.h"
#include "plana/asset/Terrain.h"
#include "plana/landscape/LandscapeComponents.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

// Smaller gaps and overlaps are how things normally stand on and against each other.
constexpr f64 ToleranceM = 0.02;
constexpr f64 Unreachable = std::numeric_limits<f64>::infinity();
constexpr u32 RaysPerSide = 64;
// Off the middle, where the edges of symmetric meshes are.
constexpr f64 RayOffsetU = 0.437;
constexpr f64 RayOffsetV = 0.561;
// Fewer rays than this are where a ray ran along an edge.
constexpr u32 MinOverlappingRays = 4;
constexpr usize MaxLowestPoints = 256;

using Triangle = std::array<core::DVec3, 3>;

struct Part {
    world::EntityId Entity{};
    EntityBounds Bounds;
};

struct Thing {
    std::vector<Part> Parts;
    EntityBounds Bounds;
};

// A grid of rays along +Axis through a box.
struct RayGrid {
    glm::length_t Axis;
    // Right-handed with Axis, so that the sign of a projected area tells which side of a triangle the ray meets.
    glm::length_t AxisU;
    glm::length_t AxisV;
    EntityBounds Box;

    RayGrid(glm::length_t InAxis, const EntityBounds& InBox)
        : Axis(InAxis)
        , AxisU((InAxis + 1) % 3)
        , AxisV((InAxis + 2) % 3)
        , Box(InBox) {}

    [[nodiscard]] core::DVec2 GetRay(u32 U, u32 V) const {
        return {
            Box.Min[AxisU] + (static_cast<f64>(U) + RayOffsetU) * GetStep(AxisU),
            Box.Min[AxisV] + (static_cast<f64>(V) + RayOffsetV) * GetStep(AxisV),
        };
    }
    [[nodiscard]] f64 GetStep(glm::length_t Side) const {
        return (Box.Max[Side] - Box.Min[Side]) / static_cast<f64>(RaysPerSide);
    }
    // The first and the last ray that can be between Min and Max.
    [[nodiscard]] std::pair<u32, u32> FindRays(glm::length_t Side, f64 Min, f64 Max) const {
        const auto ToRay = [&](f64 Position) {
            const f64 Ray = (Position - Box.Min[Side]) / GetStep(Side);
            return static_cast<u32>(std::clamp(Ray, 0.0, static_cast<f64>(RaysPerSide - 1u)));
        };
        return {ToRay(Min), ToRay(Max)};
    }
};

struct Hit {
    u32 Ray = 0;
    f64 Distance = 0.0;
    // Whether the ray goes into the solid there or comes out of it.
    bool Enters = false;
};

struct Interval {
    f64 Begin = 0.0;
    f64 End = 0.0;
};

// What one ray meets of one thing. Surfaces belong to no closed solid, such as a floor that is a single plane.
struct RayContents {
    std::vector<Interval> Solids;
    std::vector<Hit> Surfaces;

    [[nodiscard]] bool IsEmpty() const {
        return Solids.empty() && Surfaces.empty();
    }
};

struct ContactInfo {
    bool Touches = false;
    std::optional<core::DVec3> WayOutM;
};

[[nodiscard]] EntityBounds Inflate(const EntityBounds& Bounds) {
    return {.Min = Bounds.Min - core::DVec3{ToleranceM}, .Max = Bounds.Max + core::DVec3{ToleranceM}};
}

[[nodiscard]] bool OverlapAlong(const EntityBounds& A, const EntityBounds& B, glm::length_t Axis) {
    return A.Min[Axis] < B.Max[Axis] && B.Min[Axis] < A.Max[Axis];
}

[[nodiscard]] bool Overlap(const EntityBounds& A, const EntityBounds& B) {
    return OverlapAlong(A, B, 0) && OverlapAlong(A, B, 1) && OverlapAlong(A, B, 2);
}

// Whether a ray along any axis through Box can meet the triangle.
[[nodiscard]] bool CrossesRaysOf(const EntityBounds& Box, const Triangle& Drawn) {
    const EntityBounds Around{
        .Min = glm::min(glm::min(Drawn[0], Drawn[1]), Drawn[2]),
        .Max = glm::max(glm::max(Drawn[0], Drawn[1]), Drawn[2]),
    };
    u32 Axes = 0;
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        Axes += OverlapAlong(Around, Box, Axis) ? 1u : 0u;
    }
    return Axes >= 2u;
}

struct Ground {
    world::EntityId Entity{};
    world::GlobalTransformComponent Global;
    asset::TerrainAssetPtr Terrain;

    // Below zero under the ground. None beside the terrain.
    [[nodiscard]] std::optional<f64> FindHeightAboveM(const core::DVec3& Point) const {
        const core::Vec3 FromOrigin{Point - Global.Position.ToDVec3()};
        const core::Vec3 Local = glm::inverse(Global.Rotation) * FromOrigin / Global.Scale;
        const std::optional<asset::TerrainSample> Surface = asset::SampleTerrain(*Terrain, {Local.x, Local.z});
        return Surface.has_value() ? std::optional(static_cast<f64>((Local.y - Surface->HeightM) * Global.Scale.y))
                                   : std::nullopt;
    }
};

[[nodiscard]] world::EntityId FindTop(const world::World& SourceWorld, world::EntityId Entity) {
    world::EntityId Top = Entity;
    while (const auto* const Link = SourceWorld.TryGet<world::ChildOfComponent>(Top)) {
        const world::EntityId Above = SourceWorld.Resolve(Link->Parent);
        if (!Above.IsValid()) {
            break;
        }
        Top = Above;
    }
    return Top;
}

[[nodiscard]] bool IsSkinned(const asset::AssetManager& Assets, const world::MeshComponent& Mesh) {
    const asset::CookedModelEntry* const Model = Assets.FindCookedModel(Mesh.MeshAssetPath.GetPath());
    return Model != nullptr && !Model->SkeletonLogicalPath.empty();
}

// Every drawn thing by the top of its ChildOf chain, without those that have a skinned part.
[[nodiscard]] std::map<world::EntityId, Thing> CollectThings(
    const world::World& SourceWorld,
    asset::AssetManager& Assets
) {
    std::map<world::EntityId, Thing> Things;
    std::set<world::EntityId> Skinned;
    SourceWorld.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent& Mesh) {
        const bool IsGrass = SourceWorld.TryGet<landscape::GroundCoverComponent>(Entity) != nullptr;
        if (IsGrass || !world::IsShown(SourceWorld, Entity)) {
            return;
        }
        const world::EntityId Top = FindTop(SourceWorld, Entity);
        if (IsSkinned(Assets, Mesh)) {
            Skinned.insert(Top);
            return;
        }
        const std::optional<EntityBounds> Bounds = MeasureEntityBounds(SourceWorld, Assets, std::span{&Entity, 1u});
        if (!Bounds.has_value()) {
            return;
        }
        Thing& Owner = Things[Top];
        Owner.Bounds = Owner.Parts.empty() ? *Bounds : Owner.Bounds.JoinedWith(*Bounds);
        Owner.Parts.push_back({.Entity = Entity, .Bounds = *Bounds});
    });
    std::erase_if(Things, [&](const auto& Item) {
        return Skinned.contains(Item.first);
    });
    return Things;
}

// Those of the parts Box reaches that a ray through Box can meet.
[[nodiscard]] std::vector<Triangle> CollectTriangles(
    const world::World& SourceWorld,
    asset::AssetManager& Assets,
    std::span<const Part> Parts,
    const EntityBounds& Box
) {
    std::vector<Triangle> Triangles;
    for (const auto& [Entity, Bounds] : Parts) {
        if (!Overlap(Bounds, Box)) {
            continue;
        }
        const auto& Global = SourceWorld.Get<world::GlobalTransformComponent>(Entity);
        const asset::MeshGeometry Geometry =
            asset::LoadMeshGeometry(&Assets, SourceWorld.Get<world::MeshComponent>(Entity).MeshAssetPath.GetPath());
        std::vector<core::DVec3> Positions;
        Positions.reserve(Geometry.Positions.size());
        for (const core::Vec3& Position : Geometry.Positions) {
            Positions.push_back(Global.TransformPoint(Position).ToDVec3());
        }
        const bool Mirrored = Global.Scale.x * Global.Scale.y * Global.Scale.z < 0.0f;
        for (usize First = 0; First + 2u < Geometry.Indices.size(); First += 3u) {
            const std::span<const u32, 3> Corners{&Geometry.Indices[First], 3u};
            if (std::ranges::max(Corners) >= Positions.size()) {
                continue;
            }
            Triangle Drawn{Positions[Corners[0]], Positions[Corners[1]], Positions[Corners[2]]};
            if (!CrossesRaysOf(Box, Drawn)) {
                continue;
            }
            if (Mirrored) {
                std::swap(Drawn[1], Drawn[2]);
            }
            Triangles.push_back(Drawn);
        }
    }
    return Triangles;
}

[[nodiscard]] f64 Cross(const core::DVec2& A, const core::DVec2& B) {
    return A.x * B.y - A.y * B.x;
}

// Area is twice the signed area as the ray sees it.
struct ProjectedTriangle {
    std::array<core::DVec2, 3> Corners{};
    std::array<f64, 3> Distances{};
    f64 Area = 0.0;

    ProjectedTriangle(const Triangle& Source, const RayGrid& Grid) {
        for (usize Corner = 0; Corner < Source.size(); ++Corner) {
            Corners[Corner] = {Source[Corner][Grid.AxisU], Source[Corner][Grid.AxisV]};
            Distances[Corner] = Source[Corner][Grid.Axis];
        }
        Area = Cross(Corners[1] - Corners[0], Corners[2] - Corners[0]);
    }
    [[nodiscard]] std::optional<f64> FindDistance(const core::DVec2& Point) const {
        if (Area == 0.0) {
            return std::nullopt;
        }
        const f64 A = Cross(Corners[1] - Point, Corners[2] - Point) / Area;
        const f64 B = Cross(Corners[2] - Point, Corners[0] - Point) / Area;
        const f64 C = 1.0 - A - B;
        if (A < 0.0 || B < 0.0 || C < 0.0) {
            return std::nullopt;
        }
        return A * Distances[0] + B * Distances[1] + C * Distances[2];
    }
};

// Leaves out the rays that met nothing in Before.
[[nodiscard]] std::vector<RayContents> ShootRays(
    const RayGrid& Grid,
    std::span<const Triangle> Triangles,
    std::span<const RayContents> Before = {}
) {
    std::vector<Hit> Hits;
    for (const Triangle& Drawn : Triangles) {
        const core::DVec3 Min = glm::min(glm::min(Drawn[0], Drawn[1]), Drawn[2]);
        const core::DVec3 Max = glm::max(glm::max(Drawn[0], Drawn[1]), Drawn[2]);
        const EntityBounds Box{.Min = Min, .Max = Max};
        if (!OverlapAlong(Box, Grid.Box, Grid.AxisU) || !OverlapAlong(Box, Grid.Box, Grid.AxisV)) {
            continue;
        }
        const ProjectedTriangle Projected(Drawn, Grid);
        const auto [FirstU, LastU] = Grid.FindRays(Grid.AxisU, Min[Grid.AxisU], Max[Grid.AxisU]);
        const auto [FirstV, LastV] = Grid.FindRays(Grid.AxisV, Min[Grid.AxisV], Max[Grid.AxisV]);
        for (u32 V = FirstV; V <= LastV; ++V) {
            for (u32 U = FirstU; U <= LastU; ++U) {
                const u32 Ray = V * RaysPerSide + U;
                if (!Before.empty() && Before[Ray].IsEmpty()) {
                    continue;
                }
                if (const std::optional<f64> Distance = Projected.FindDistance(Grid.GetRay(U, V))) {
                    // The front of a triangle has its corners counterclockwise, so its normal points against the ray.
                    Hits.push_back({.Ray = Ray, .Distance = *Distance, .Enters = Projected.Area < 0.0});
                }
            }
        }
    }
    std::ranges::sort(Hits, [](const Hit& A, const Hit& B) {
        return std::tuple(A.Ray, A.Distance, !A.Enters) < std::tuple(B.Ray, B.Distance, !B.Enters);
    });

    std::vector<RayContents> Rays(static_cast<usize>(RaysPerSide) * RaysPerSide);
    std::vector<Hit> Open;
    for (usize Index = 0; Index < Hits.size(); ++Index) {
        const Hit& Met = Hits[Index];
        RayContents& Contents = Rays[Met.Ray];
        if (Met.Enters) {
            Open.push_back(Met);
        } else if (Open.empty()) {
            Contents.Surfaces.push_back(Met);
        } else {
            const Hit Entered = Open.back();
            Open.pop_back();
            if (Open.empty()) {
                Contents.Solids.push_back({.Begin = Entered.Distance, .End = Met.Distance});
            }
        }
        if (Index + 1u == Hits.size() || Hits[Index + 1u].Ray != Met.Ray) {
            Contents.Surfaces.insert(Contents.Surfaces.end(), Open.begin(), Open.end());
            Open.clear();
        }
    }
    return Rays;
}

// How far the checked thing has to move along the ray and against it.
struct WaysOut {
    f64 Along = 0.0;
    f64 Against = 0.0;

    void Need(f64 NeededAlong, f64 NeededAgainst) {
        Along = std::max(Along, NeededAlong);
        Against = std::max(Against, NeededAgainst);
    }
};

[[nodiscard]] bool IsInside(f64 Distance, const Interval& Solid) {
    return Distance > Solid.Begin && Distance < Solid.End;
}

[[nodiscard]] bool AddOverlaps(const RayContents& Checked, const RayContents& Other, WaysOut& Ways) {
    bool Overlaps = false;
    for (const Interval& Solid : Checked.Solids) {
        for (const Interval& Blocking : Other.Solids) {
            if (std::min(Solid.End, Blocking.End) > std::max(Solid.Begin, Blocking.Begin)) {
                Ways.Need(Blocking.End - Solid.Begin, Solid.End - Blocking.Begin);
                Overlaps = true;
            }
        }
        for (const Hit& Surface : Other.Surfaces) {
            if (IsInside(Surface.Distance, Solid)) {
                Ways.Need(
                    Surface.Enters ? Unreachable : Surface.Distance - Solid.Begin,
                    Surface.Enters ? Solid.End - Surface.Distance : Unreachable
                );
                Overlaps = true;
            }
        }
    }
    for (const Hit& Surface : Checked.Surfaces) {
        for (const Interval& Blocking : Other.Solids) {
            if (IsInside(Surface.Distance, Blocking)) {
                Ways.Need(
                    Surface.Enters ? Blocking.End - Surface.Distance : Unreachable,
                    Surface.Enters ? Unreachable : Surface.Distance - Blocking.Begin
                );
                Overlaps = true;
            }
        }
    }
    return Overlaps;
}

[[nodiscard]] std::vector<f64> ListDistances(const RayContents& Contents) {
    std::vector<f64> Distances;
    for (const Interval& Solid : Contents.Solids) {
        Distances.push_back(Solid.Begin);
        Distances.push_back(Solid.End);
    }
    for (const Hit& Surface : Contents.Surfaces) {
        Distances.push_back(Surface.Distance);
    }
    return Distances;
}

[[nodiscard]] bool Touch(const RayContents& Checked, const RayContents& Other) {
    const std::vector<f64> Near = ListDistances(Other);
    return !Near.empty() && std::ranges::any_of(ListDistances(Checked), [&](f64 Distance) {
        return std::ranges::any_of(Near, [&](f64 Against) {
            return std::abs(Distance - Against) <= ToleranceM;
        });
    });
}

[[nodiscard]] ContactInfo MeasureContact(
    std::span<const Triangle> Checked,
    std::span<const Triangle> Other,
    const EntityBounds& Shared
) {
    ContactInfo Contact;
    f64 ShortestM = Unreachable;
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        const RayGrid Grid(Axis, Shared);
        const std::vector<RayContents> CheckedRays = ShootRays(Grid, Checked);
        const std::vector<RayContents> OtherRays = ShootRays(Grid, Other, CheckedRays);
        WaysOut Ways;
        u32 OverlappingRays = 0;
        for (usize Ray = 0; Ray < CheckedRays.size(); ++Ray) {
            OverlappingRays += AddOverlaps(CheckedRays[Ray], OtherRays[Ray], Ways) ? 1u : 0u;
            Contact.Touches = Contact.Touches || Touch(CheckedRays[Ray], OtherRays[Ray]);
        }
        if (OverlappingRays < MinOverlappingRays) {
            continue;
        }
        Contact.Touches = true;
        const f64 WayM = Ways.Along <= Ways.Against ? Ways.Along : -Ways.Against;
        if (std::abs(WayM) < ShortestM) {
            ShortestM = std::abs(WayM);
            Contact.WayOutM = core::DVec3{0.0};
            (*Contact.WayOutM)[Axis] = WayM;
        }
    }
    if (ShortestM <= ToleranceM) {
        Contact.WayOutM.reset();
    }
    return Contact;
}

// Walls that meet in a corner overlap by exactly the thickness of one of them, and only at an end.
[[nodiscard]] bool IsCornerJoint(const EntityBounds& A, const EntityBounds& B, const core::DVec3& WayOutM) {
    constexpr f64 FlushM = 0.001;
    constexpr f64 MaxSharedPart = 0.5;
    const core::DVec3 SizeA = A.Max - A.Min;
    const core::DVec3 SizeB = B.Max - B.Min;
    const core::DVec3 Shared = glm::min(A.Max, B.Max) - glm::max(A.Min, B.Min);
    const f64 WayM = glm::length(WayOutM);
    bool Flush = false;
    for (glm::length_t Axis = 0; Axis < 3; ++Axis) {
        Flush = Flush ||
            (WayOutM[Axis] != 0.0 && (std::abs(WayM - SizeA[Axis]) < FlushM || std::abs(WayM - SizeB[Axis]) < FlushM));
    }
    const f64 SharedM3 = Shared.x * Shared.y * Shared.z;
    return Flush && SharedM3 < MaxSharedPart * SizeA.x * SizeA.y * SizeA.z &&
        SharedM3 < MaxSharedPart * SizeB.x * SizeB.y * SizeB.z;
}

[[nodiscard]] std::vector<Ground> CollectGrounds(const world::World& SourceWorld, asset::AssetManager& Assets) {
    std::vector<Ground> Grounds;
    SourceWorld.Each<landscape::TerrainComponent, physics::ColliderComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const landscape::TerrainComponent&,
            const physics::ColliderComponent& Collider,
            const world::GlobalTransformComponent& Global) {
            if (Collider.TerrainAssetPath.GetPath().empty() || !world::IsShown(SourceWorld, Entity)) {
                return;
            }
            const asset::TerrainLease Lease = Assets.LoadTerrainSync(Collider.TerrainAssetPath.GetPath());
            if (asset::TerrainAssetPtr Terrain = Assets.TryGetTerrain(Lease.Get()); Terrain != nullptr) {
                Grounds.push_back({.Entity = Entity, .Global = Global, .Terrain = std::move(Terrain)});
            }
        }
    );
    return Grounds;
}

[[nodiscard]] bool FallsByItself(const world::World& SourceWorld, world::EntityId Top) {
    const auto* const Body = SourceWorld.TryGet<physics::RigidBodyComponent>(Top);
    const bool Falls = Body != nullptr && Body->Enabled && Body->MotionKind == physics::BodyMotionKind::Dynamic &&
        Body->GravityScale > 0.0f;
    return Falls || SourceWorld.TryGet<physics::CharacterControllerComponent>(Top) != nullptr;
}

// The corners that are lowest, because thin legs can stand between the rays of a grid.
[[nodiscard]] std::vector<core::DVec3> FindLowestPoints(std::span<const Triangle> Triangles) {
    std::vector<core::DVec3> Points;
    Points.reserve(Triangles.size() * 3u);
    for (const Triangle& Drawn : Triangles) {
        Points.insert(Points.end(), Drawn.begin(), Drawn.end());
    }
    const auto IsLower = [](const core::DVec3& A, const core::DVec3& B) {
        return std::tuple(A.y, A.x, A.z) < std::tuple(B.y, B.x, B.z);
    };
    std::ranges::sort(Points, IsLower);
    const auto Repeated = std::ranges::unique(Points);
    Points.erase(Repeated.begin(), Repeated.end());
    Points.resize(std::min(Points.size(), MaxLowestPoints));
    return Points;
}

// How a thing stands on a terrain. On a slope a part of it is always in the ground or above it, so it is buried only
// when all of its foot is.
struct StandInfo {
    std::optional<f64> HeightM;
    std::optional<f64> BuriedM;
};

[[nodiscard]] StandInfo MeasureStand(const Ground& Under, std::span<const Triangle> Triangles) {
    StandInfo Stand;
    for (const Triangle& Drawn : Triangles) {
        for (const core::DVec3& Point : Drawn) {
            if (const std::optional<f64> HeightM = Under.FindHeightAboveM(Point)) {
                Stand.HeightM = std::min(Stand.HeightM.value_or(Unreachable), *HeightM);
            }
        }
    }
    const std::vector<core::DVec3> LowestPoints = FindLowestPoints(Triangles);
    f64 HighestM = -Unreachable;
    for (const core::DVec3& Point : LowestPoints) {
        if (Point.y <= LowestPoints.front().y + ToleranceM) {
            HighestM = std::max(HighestM, Under.FindHeightAboveM(Point).value_or(Unreachable));
        }
    }
    if (HighestM < -ToleranceM) {
        Stand.BuriedM = -HighestM;
    }
    return Stand;
}

// The smallest height of the checked thing above Other, where Other is under it.
[[nodiscard]] std::optional<f64> MeasureHeightAbove(
    std::span<const Triangle> Checked,
    std::span<const Triangle> Other,
    const EntityBounds& CheckedBounds
) {
    f64 HeightM = Unreachable;
    const RayGrid Down(1, Inflate(CheckedBounds));
    const std::vector<RayContents> CheckedRays = ShootRays(Down, Checked);
    const std::vector<RayContents> OtherRays = ShootRays(Down, Other, CheckedRays);
    for (usize Ray = 0; Ray < CheckedRays.size(); ++Ray) {
        const std::vector<f64> Below = ListDistances(OtherRays[Ray]);
        for (const f64 Bottom : ListDistances(CheckedRays[Ray])) {
            for (const f64 Top : Below) {
                HeightM = Top <= Bottom ? std::min(HeightM, Bottom - Top) : HeightM;
            }
        }
    }
    const std::vector<core::DVec3> LowestPoints = FindLowestPoints(Checked);
    for (const Triangle& Drawn : Other) {
        const ProjectedTriangle Projected(Drawn, Down);
        for (const core::DVec3& Point : LowestPoints) {
            const std::optional<f64> Top = Projected.FindDistance({Point[Down.AxisU], Point[Down.AxisV]});
            HeightM = Top.has_value() && *Top <= Point.y ? std::min(HeightM, Point.y - *Top) : HeightM;
        }
    }
    return HeightM == Unreachable ? std::nullopt : std::optional(HeightM);
}

}  // namespace

PlacementInfo CheckPlacement(const world::World& SourceWorld, asset::AssetManager& Assets, world::EntityId Entity) {
    PlacementInfo Info;
    const world::EntityId Top = FindTop(SourceWorld, Entity);
    std::map<world::EntityId, Thing> Things = CollectThings(SourceWorld, Assets);
    const auto Found = Things.find(Top);
    if (Found == Things.end()) {
        return Info;
    }
    const Thing Checked = std::move(Found->second);
    Things.erase(Found);
    const EntityBounds Around = Inflate(Checked.Bounds);
    bool TouchesSomething = false;
    for (const auto& [Other, Drawn] : Things) {
        const EntityBounds OtherAround = Inflate(Drawn.Bounds);
        if (!Overlap(Around, OtherAround)) {
            continue;
        }
        const EntityBounds Shared{
            .Min = glm::max(Around.Min, OtherAround.Min),
            .Max = glm::min(Around.Max, OtherAround.Max),
        };
        const ContactInfo Contact = MeasureContact(
            CollectTriangles(SourceWorld, Assets, Checked.Parts, Shared),
            CollectTriangles(SourceWorld, Assets, Drawn.Parts, Shared),
            Shared
        );
        TouchesSomething = TouchesSomething || Contact.Touches;
        if (Contact.WayOutM.has_value() && !IsCornerJoint(Checked.Bounds, Drawn.Bounds, *Contact.WayOutM)) {
            Info.Overlaps.push_back({.Other = Other, .WayOutM = *Contact.WayOutM});
        }
    }
    std::ranges::stable_sort(Info.Overlaps, std::ranges::greater{}, [](const PlacementOverlap& Overlap) {
        return glm::length(Overlap.WayOutM);
    });
    // What stands on a floor can be in a cellar.
    if (TouchesSomething) {
        return Info;
    }

    const std::vector<Triangle> Triangles = CollectTriangles(SourceWorld, Assets, Checked.Parts, Around);
    EntityBounds Under = Around;
    FloatingInfo Floating;
    bool SomethingIsLower = false;
    for (const Ground& Drawn : CollectGrounds(SourceWorld, Assets)) {
        const StandInfo Stand = MeasureStand(Drawn, Triangles);
        if (Stand.BuriedM.has_value()) {
            Info.Overlaps.push_back({.Other = Drawn.Entity, .WayOutM = {0.0, *Stand.BuriedM, 0.0}});
        }
        if (Stand.HeightM.has_value() && *Stand.HeightM <= ToleranceM) {
            return Info;
        }
        if (Stand.HeightM.has_value() && (!Floating.Below.IsValid() || *Stand.HeightM < Floating.HeightM)) {
            Floating = {.Below = Drawn.Entity, .HeightM = *Stand.HeightM};
        }
        SomethingIsLower = true;
    }
    if (FallsByItself(SourceWorld, Top)) {
        return Info;
    }
    for (const auto& [Other, Drawn] : Things) {
        if (Drawn.Bounds.Min.y >= Checked.Bounds.Min.y) {
            continue;
        }
        Under.Min.y = std::min(Under.Min.y, Drawn.Bounds.Min.y);
        SomethingIsLower = SomethingIsLower || Drawn.Bounds.Max.y <= Checked.Bounds.Min.y + ToleranceM;
        if (!OverlapAlong(Around, Drawn.Bounds, 0) || !OverlapAlong(Around, Drawn.Bounds, 2)) {
            continue;
        }
        const std::optional<f64> HeightM =
            MeasureHeightAbove(Triangles, CollectTriangles(SourceWorld, Assets, Drawn.Parts, Under), Checked.Bounds);
        if (HeightM.has_value() && (!Floating.Below.IsValid() || *HeightM < Floating.HeightM)) {
            Floating = {.Below = Other, .HeightM = *HeightM};
        }
    }
    // The first floor of a scene has nothing lower either.
    if (Floating.Below.IsValid() || SomethingIsLower) {
        Info.Floating = Floating;
    }
    return Info;
}

}  // namespace plana::runtime
