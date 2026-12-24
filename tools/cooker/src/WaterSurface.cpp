#include "WaterSurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

constexpr f32 GravityMps2 = 9.81f;
// Energy a kilogram of water loses per second: below the first the surface stays closed, above the second it is white.
constexpr f32 FoamStartWattPerKg = 0.6f;
constexpr f32 FoamFullWattPerKg = 3.0f;
constexpr f32 FoamGrowthPerSec = 2.5f;
constexpr f32 FoamLifeSec = 1.6f;
constexpr f32 LossBlurM = 0.2f;
constexpr u32 MaxFoamSweeps = 400;
constexpr f32 FoamSweepTolerance = 1e-4f;

constexpr u32 BankRings = 2;  // cells the surface mesh reaches into the bank
constexpr f32 BankSinkM = 0.02f;  // how far under the bank the mesh stays where the ground lies lower than the water
// Shallower water belongs to the bank: it creeps up the rocks, and a mesh that followed it would wrap them.
constexpr f32 ThinFilmM = 0.03f;

struct Grid {
    i64 CountX = 0;
    i64 CountZ = 0;

    [[nodiscard]] bool Has(i64 X, i64 Z) const {
        return X >= 0 && Z >= 0 && X < CountX && Z < CountZ;
    }
    [[nodiscard]] usize IndexOf(i64 X, i64 Z) const {
        return static_cast<usize>(Z * CountX + X);
    }
};

Grid GridOf(const asset::WaterFlowMap& Map) {
    return Grid{.CountX = Map.Header.CellCountX, .CountZ = Map.Header.CellCountZ};
}

const asset::WaterFlowCell* FindWet(const asset::WaterFlowMap& Map, const Grid& Cells, i64 X, i64 Z) {
    if (!Cells.Has(X, Z)) {
        return nullptr;
    }
    const asset::WaterFlowCell& Cell = Map.Cells[Cells.IndexOf(X, Z)];
    return Cell.DepthM > 0.0f ? &Cell : nullptr;
}

f32 EnergyPerKg(const asset::WaterFlowCell& Cell) {
    const f32 SpeedSquared = Cell.VelocityXMps * Cell.VelocityXMps + Cell.VelocityZMps * Cell.VelocityZMps;
    return GravityMps2 * Cell.SurfaceHeightM + 0.5f * SpeedSquared;
}

// Per meter; one sided next to a bank.
f32 EnergySlope(
    const asset::WaterFlowCell& Cell,
    const asset::WaterFlowCell* Before,
    const asset::WaterFlowCell* After,
    f32 CellSizeM
) {
    const f32 Steps = (Before != nullptr ? 1.0f : 0.0f) + (After != nullptr ? 1.0f : 0.0f);
    if (Steps == 0.0f) {
        return 0.0f;
    }
    const f32 Low = EnergyPerKg(Before != nullptr ? *Before : Cell);
    const f32 High = EnergyPerKg(After != nullptr ? *After : Cell);
    return (High - Low) / (Steps * CellSizeM);
}

std::vector<f32> MeasureEnergyLoss(const asset::WaterFlowMap& Map) {
    const Grid Cells = GridOf(Map);
    std::vector<f32> LossWattPerKg(Map.Cells.size(), 0.0f);
    for (i64 Z = 0; Z < Cells.CountZ; ++Z) {
        for (i64 X = 0; X < Cells.CountX; ++X) {
            if (const asset::WaterFlowCell* const Cell = FindWet(Map, Cells, X, Z)) {
                const f32 SlopeX = EnergySlope(
                    *Cell,
                    FindWet(Map, Cells, X - 1, Z),
                    FindWet(Map, Cells, X + 1, Z),
                    Map.Header.CellSizeM
                );
                const f32 SlopeZ = EnergySlope(
                    *Cell,
                    FindWet(Map, Cells, X, Z - 1),
                    FindWet(Map, Cells, X, Z + 1),
                    Map.Header.CellSizeM
                );
                LossWattPerKg[Cells.IndexOf(X, Z)] = -(Cell->VelocityXMps * SlopeX + Cell->VelocityZMps * SlopeZ);
            }
        }
    }
    return LossWattPerKg;
}

void Blur(std::vector<f32>& Values, const asset::WaterFlowMap& Map) {
    const Grid Cells = GridOf(Map);
    const std::vector<f32> Before = Values;
    for (i64 Z = 0; Z < Cells.CountZ; ++Z) {
        for (i64 X = 0; X < Cells.CountX; ++X) {
            if (FindWet(Map, Cells, X, Z) == nullptr) {
                continue;
            }
            const f32 Center = Before[Cells.IndexOf(X, Z)];
            f32 Sum = Center;
            for (const auto& [StepX, StepZ] : {std::array<i64, 2>{-1, 0}, {1, 0}, {0, -1}, {0, 1}}) {
                Sum += Cells.Has(X + StepX, Z + StepZ) ? Before[Cells.IndexOf(X + StepX, Z + StepZ)] : Center;
            }
            Values[Cells.IndexOf(X, Z)] = Sum / 5.0f;
        }
    }
}

// The surface beside the water: the mean of the neighbors found so far, but under the ground where that lies lower.
std::vector<std::optional<f32>> ExtendSurface(const asset::WaterFlowMap& Map) {
    const Grid Cells = GridOf(Map);
    std::vector<std::optional<f32>> HeightsM(Map.Cells.size());
    for (usize Index = 0; Index < Map.Cells.size(); ++Index) {
        if (Map.Cells[Index].DepthM >= ThinFilmM) {
            HeightsM[Index] = Map.Cells[Index].SurfaceHeightM;
        }
    }
    for (u32 Ring = 0; Ring < BankRings; ++Ring) {
        const std::vector<std::optional<f32>> Before = HeightsM;
        for (i64 Z = 0; Z < Cells.CountZ; ++Z) {
            for (i64 X = 0; X < Cells.CountX; ++X) {
                const usize Index = Cells.IndexOf(X, Z);
                if (Before[Index]) {
                    continue;
                }
                f32 Sum = 0.0f;
                f32 Count = 0.0f;
                for (i64 NearZ = Z - 1; NearZ <= Z + 1; ++NearZ) {
                    for (i64 NearX = X - 1; NearX <= X + 1; ++NearX) {
                        if (Cells.Has(NearX, NearZ) && Before[Cells.IndexOf(NearX, NearZ)]) {
                            Sum += Before[Cells.IndexOf(NearX, NearZ)].value_or(0.0f);
                            Count += 1.0f;
                        }
                    }
                }
                if (Count > 0.0f) {
                    const f32 GroundHeightM = Map.Cells[Index].SurfaceHeightM - Map.Cells[Index].DepthM;
                    HeightsM[Index] = std::min(Sum / Count, GroundHeightM - BankSinkM);
                }
            }
        }
    }
    return HeightsM;
}

struct SurfaceCorner {
    f32 HeightM = 0.0f;
    core::Vec2 VelocityXzMps{0.0f, 0.0f};
    f32 Foam = 0.0f;
};

// The mean of the up to four cells that meet at the corner. Flow and foam come from the wet ones only.
SurfaceCorner MeetAtCorner(
    const asset::WaterFlowMap& Map,
    std::span<const std::optional<f32>> HeightsM,
    i64 CornerX,
    i64 CornerZ
) {
    const Grid Cells = GridOf(Map);
    SurfaceCorner Corner{};
    f32 Heights = 0.0f;
    f32 Wet = 0.0f;
    for (i64 Z = CornerZ - 1; Z <= CornerZ; ++Z) {
        for (i64 X = CornerX - 1; X <= CornerX; ++X) {
            if (!Cells.Has(X, Z) || !HeightsM[Cells.IndexOf(X, Z)]) {
                continue;
            }
            Corner.HeightM += HeightsM[Cells.IndexOf(X, Z)].value_or(0.0f);
            Heights += 1.0f;
            if (const asset::WaterFlowCell* const Cell = FindWet(Map, Cells, X, Z)) {
                Corner.VelocityXzMps += core::Vec2{Cell->VelocityXMps, Cell->VelocityZMps};
                Corner.Foam += Cell->Foam;
                Wet += 1.0f;
            }
        }
    }
    Corner.HeightM /= std::max(Heights, 1.0f);
    Corner.VelocityXzMps /= std::max(Wet, 1.0f);
    Corner.Foam /= std::max(Wet, 1.0f);
    return Corner;
}

}  // namespace

void SpreadFoam(asset::WaterFlowMap& Map) {
    const Grid Cells = GridOf(Map);
    std::vector<f32> LossWattPerKg = MeasureEnergyLoss(Map);
    const u32 BlurCount = std::max(1u, static_cast<u32>(LossBlurM / Map.Header.CellSizeM));
    for (u32 Pass = 0; Pass < BlurCount; ++Pass) {
        Blur(LossWattPerKg, Map);
    }

    // Steady upwind transport with growth and decay. The sweeps change direction so that each follows part of the flow.
    for (u32 Sweep = 0; Sweep < MaxFoamSweeps; ++Sweep) {
        const bool IsReversedX = (Sweep & 1u) != 0u;
        const bool IsReversedZ = (Sweep & 2u) != 0u;
        f32 LargestChange = 0.0f;
        for (i64 Row = 0; Row < Cells.CountZ; ++Row) {
            for (i64 Column = 0; Column < Cells.CountX; ++Column) {
                const i64 X = IsReversedX ? Cells.CountX - 1 - Column : Column;
                const i64 Z = IsReversedZ ? Cells.CountZ - 1 - Row : Row;
                const usize Index = Cells.IndexOf(X, Z);
                asset::WaterFlowCell& Cell = Map.Cells[Index];
                if (Cell.DepthM <= 0.0f) {
                    continue;
                }
                const asset::WaterFlowCell* const FromX =
                    FindWet(Map, Cells, Cell.VelocityXMps > 0.0f ? X - 1 : X + 1, Z);
                const asset::WaterFlowCell* const FromZ =
                    FindWet(Map, Cells, X, Cell.VelocityZMps > 0.0f ? Z - 1 : Z + 1);
                const f32 RateX = std::abs(Cell.VelocityXMps) / Map.Header.CellSizeM;
                const f32 RateZ = std::abs(Cell.VelocityZMps) / Map.Header.CellSizeM;
                const f32 Growth = FoamGrowthPerSec *
                    std::clamp((LossWattPerKg[Index] - FoamStartWattPerKg) / (FoamFullWattPerKg - FoamStartWattPerKg),
                               0.0f,
                               1.0f);
                const f32 Arriving =
                    RateX * (FromX != nullptr ? FromX->Foam : 0.0f) + RateZ * (FromZ != nullptr ? FromZ->Foam : 0.0f);
                const f32 Foam = (Growth + Arriving) / (Growth + RateX + RateZ + 1.0f / FoamLifeSec);
                LargestChange = std::max(LargestChange, std::abs(Foam - Cell.Foam));
                Cell.Foam = Foam;
            }
        }
        if (LargestChange < FoamSweepTolerance) {
            return;
        }
    }
}

RawMeshCookInput MakeWaterSurfaceMesh(const asset::WaterFlowMap& Map) {
    const Grid Cells = GridOf(Map);
    const Grid Corners{.CountX = Cells.CountX + 1, .CountZ = Cells.CountZ + 1};
    const std::vector<std::optional<f32>> HeightsM = ExtendSurface(Map);
    RawMeshCookInput Mesh{};
    Mesh.VertexFlags = asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0 |
        asset::MeshVertexFlags::HasTextureCoordinate1;

    std::vector<std::optional<u32>> VertexOfCorner(static_cast<usize>(Corners.CountX * Corners.CountZ));
    const auto VertexAt = [&](i64 X, i64 Z) {
        std::optional<u32>& Vertex = VertexOfCorner[Corners.IndexOf(X, Z)];
        if (!Vertex) {
            Vertex = static_cast<u32>(Mesh.Vertices.size());
            const SurfaceCorner Corner = MeetAtCorner(Map, HeightsM, X, Z);
            const core::Vec3 Position{
                Map.Header.MinXM + static_cast<f32>(X) * Map.Header.CellSizeM,
                Corner.HeightM,
                Map.Header.MinZM + static_cast<f32>(Z) * Map.Header.CellSizeM,
            };
            Mesh.Vertices.push_back(
                asset::PbrStaticVertex{
                    .Position = {Position.x, Position.y, Position.z},
                    .Normal = {0.0f, 0.0f, 0.0f},
                    .Uv0 = {Position.x, Position.z},
                }
            );
            const u32 Foam = static_cast<u32>(std::lround(std::clamp(Corner.Foam, 0.0f, 1.0f) * 255.0f));
            Mesh.ExtraVertices.push_back(
                asset::ExtraMeshVertex{
                    .Color0Rgba8 = 0xFF000000u | (Foam << 16u),
                    .Uv1 = {Corner.VelocityXzMps.x, Corner.VelocityXzMps.y},
                }
            );
        }
        return Vertex.value_or(0u);
    };

    for (i64 Z = 0; Z < Cells.CountZ; ++Z) {
        for (i64 X = 0; X < Cells.CountX; ++X) {
            if (HeightsM[Cells.IndexOf(X, Z)]) {
                const std::array<u32, 4> Quad{
                    VertexAt(X, Z),
                    VertexAt(X, Z + 1),
                    VertexAt(X + 1, Z + 1),
                    VertexAt(X + 1, Z)
                };
                Mesh.Indices.insert(Mesh.Indices.end(), {Quad[0], Quad[1], Quad[2], Quad[0], Quad[2], Quad[3]});
            }
        }
    }

    const auto PositionOf = [&Mesh](u32 Vertex) {
        const std::array<f32, 3>& Position = Mesh.Vertices[Vertex].Position;
        return core::Vec3{Position[0], Position[1], Position[2]};
    };
    for (usize Index = 0; Index < Mesh.Indices.size(); Index += 3u) {
        const std::span<const u32> Face = std::span<const u32>(Mesh.Indices).subspan(Index, 3u);
        const core::Vec3 A = PositionOf(Face[0]);
        const core::Vec3 FaceNormal = glm::cross(PositionOf(Face[1]) - A, PositionOf(Face[2]) - A);
        for (const u32 Vertex : Face) {
            for (i32 Axis = 0; Axis < 3; ++Axis) {
                Mesh.Vertices[Vertex].Normal[static_cast<usize>(Axis)] += FaceNormal[Axis];
            }
        }
    }
    for (asset::PbrStaticVertex& Vertex : Mesh.Vertices) {
        const core::Vec3 Normal =
            core::SafeNormalize(core::Vec3{Vertex.Normal[0], Vertex.Normal[1], Vertex.Normal[2]}, core::Axis::Up);
        const core::Vec3 Tangent = glm::normalize(glm::cross(core::Axis::Forward, Normal));
        Vertex.Normal = {Normal.x, Normal.y, Normal.z};
        Vertex.Tangent = {Tangent.x, Tangent.y, Tangent.z, 1.0f};
    }
    return Mesh;
}

}  // namespace plana::cooker
