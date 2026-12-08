#include "plana/asset/BuiltinPrimitives.h"

#include <cmath>
#include <span>

namespace plana::asset {

namespace {

constexpr f32 HalfSizeM = 0.5f;
constexpr u32 AroundSegmentCount = 32;

void AppendQuadFace(
    BuiltinPrimitiveMesh& Mesh,
    const core::Vec3& Normal,
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& P2,
    const core::Vec3& P3
) {
    const auto Base = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Vertices.push_back({.Position = P0, .Normal = Normal, .Uv = {0.0f, 0.0f}});
    Mesh.Vertices.push_back({.Position = P1, .Normal = Normal, .Uv = {1.0f, 0.0f}});
    Mesh.Vertices.push_back({.Position = P2, .Normal = Normal, .Uv = {1.0f, 1.0f}});
    Mesh.Vertices.push_back({.Position = P3, .Normal = Normal, .Uv = {0.0f, 1.0f}});
    Mesh.Indices.insert(Mesh.Indices.end(), {Base + 0, Base + 1, Base + 2, Base + 0, Base + 2, Base + 3});
}

// Flat convex polygon, fanned from its first corner. The corners may be listed in either turning direction:
// the fan is wound so that it faces Normal.
void AppendFlatPolygon(
    BuiltinPrimitiveMesh& Mesh,
    const core::Vec3& Normal,
    std::span<const core::Vec3> Corners,
    std::span<const core::Vec2> Uvs
) {
    const auto Base = static_cast<u32>(Mesh.Vertices.size());
    for (usize CornerIndex = 0; CornerIndex < Corners.size(); ++CornerIndex) {
        Mesh.Vertices.push_back({.Position = Corners[CornerIndex], .Normal = Normal, .Uv = Uvs[CornerIndex]});
    }
    const core::Vec3 FirstTriangleNormal = glm::cross(Corners[1] - Corners[0], Corners[2] - Corners[0]);
    const bool Reverse = glm::dot(FirstTriangleNormal, Normal) < 0.0f;
    for (u32 Corner = 1; Corner + 1 < static_cast<u32>(Corners.size()); ++Corner) {
        if (Reverse) {
            Mesh.Indices.insert(Mesh.Indices.end(), {Base, Base + Corner + 1, Base + Corner});
        } else {
            Mesh.Indices.insert(Mesh.Indices.end(), {Base, Base + Corner, Base + Corner + 1});
        }
    }
}

// One point of a surface-of-revolution profile around the +Y axis. Profiles run from top to bottom.
struct ProfilePoint {
    f32 RadiusM = 0.0f;
    f32 HeightM = 0.0f;
    f32 NormalRadial = 0.0f;
    f32 NormalUp = 0.0f;
    f32 V = 0.0f;
};

enum class LatheUvMapping : u8 {
    // U runs around the axis (0 to AroundUvRepeatCount), V comes from the profile point.
    Wrapped = 0,
    // U/V are X/Z projected onto the unit square: for flat caps.
    PlanarCap = 1,
};

// Rings of AroundSegmentCount + 1 vertices (the seam repeats) at each profile point, joined by quad strips.
// A strip next to a zero-radius ring (a pole, a cap center or a cone tip) emits only its non-degenerate triangle.
// AroundUvRepeatCount (whole number, so the seam matches) keeps texels roughly square: a 0.5 m radius is about
// 3.14 m around, so a 1 m tall side repeats the texture 3 times around.
void AppendLatheSurface(
    BuiltinPrimitiveMesh& Mesh,
    std::span<const ProfilePoint> Profile,
    LatheUvMapping UvMapping,
    f32 AroundUvRepeatCount = 1.0f
) {
    const auto Base = static_cast<u32>(Mesh.Vertices.size());
    for (const ProfilePoint& Point : Profile) {
        for (u32 Segment = 0; Segment <= AroundSegmentCount; ++Segment) {
            const f32 U = static_cast<f32>(Segment) / static_cast<f32>(AroundSegmentCount);
            const f32 AngleRad = U * glm::two_pi<f32>();
            const f32 SinAngle = std::sin(AngleRad);
            const f32 CosAngle = std::cos(AngleRad);
            const core::Vec3 Position{Point.RadiusM * SinAngle, Point.HeightM, Point.RadiusM * CosAngle};
            const core::Vec3 Normal = glm::normalize(
                core::Vec3{Point.NormalRadial * SinAngle, Point.NormalUp, Point.NormalRadial * CosAngle}
            );
            const core::Vec2 Uv = (UvMapping == LatheUvMapping::PlanarCap)
                ? core::Vec2{HalfSizeM + Position.x, HalfSizeM - Position.z * Point.NormalUp}
                : core::Vec2{U * AroundUvRepeatCount, Point.V};
            Mesh.Vertices.push_back({.Position = Position, .Normal = Normal, .Uv = Uv});
        }
    }

    const u32 RingStride = AroundSegmentCount + 1;
    for (u32 Ring = 0; Ring + 1 < static_cast<u32>(Profile.size()); ++Ring) {
        const bool UpperIsPoint = Profile[Ring].RadiusM <= 0.0f;
        const bool LowerIsPoint = Profile[Ring + 1].RadiusM <= 0.0f;
        for (u32 Segment = 0; Segment < AroundSegmentCount; ++Segment) {
            const u32 I0 = Base + Ring * RingStride + Segment;
            const u32 I1 = Base + (Ring + 1) * RingStride + Segment;
            const u32 I2 = Base + (Ring + 1) * RingStride + Segment + 1;
            const u32 I3 = Base + Ring * RingStride + Segment + 1;
            // Same winding as the sphere: (down the profile) x (around the axis) points outward.
            if (!LowerIsPoint) {
                Mesh.Indices.insert(Mesh.Indices.end(), {I0, I1, I2});
            }
            if (!UpperIsPoint) {
                Mesh.Indices.insert(Mesh.Indices.end(), {I0, I2, I3});
            }
        }
    }
}

BuiltinPrimitiveMesh BuildBox() {
    BuiltinPrimitiveMesh Mesh;
    constexpr f32 H = HalfSizeM;
    AppendQuadFace(Mesh, {0.0f, 0.0f, 1.0f}, {-H, -H, H}, {H, -H, H}, {H, H, H}, {-H, H, H});
    AppendQuadFace(Mesh, {0.0f, 0.0f, -1.0f}, {H, -H, -H}, {-H, -H, -H}, {-H, H, -H}, {H, H, -H});
    AppendQuadFace(Mesh, {1.0f, 0.0f, 0.0f}, {H, -H, H}, {H, -H, -H}, {H, H, -H}, {H, H, H});
    AppendQuadFace(Mesh, {-1.0f, 0.0f, 0.0f}, {-H, -H, -H}, {-H, -H, H}, {-H, H, H}, {-H, H, -H});
    AppendQuadFace(Mesh, {0.0f, 1.0f, 0.0f}, {-H, H, H}, {H, H, H}, {H, H, -H}, {-H, H, -H});
    AppendQuadFace(Mesh, {0.0f, -1.0f, 0.0f}, {-H, -H, -H}, {H, -H, -H}, {H, -H, H}, {-H, -H, H});
    return Mesh;
}

BuiltinPrimitiveMesh BuildSphere() {
    constexpr u32 Stacks = 16;
    constexpr u32 Slices = AroundSegmentCount;
    constexpr f32 Radius = HalfSizeM;

    BuiltinPrimitiveMesh Mesh;
    Mesh.Vertices.reserve(static_cast<usize>(Stacks + 1) * (Slices + 1));
    Mesh.Indices.reserve(static_cast<usize>(Stacks) * Slices * 6ULL);

    for (u32 Stack = 0; Stack <= Stacks; ++Stack) {
        const f32 V = static_cast<f32>(Stack) / static_cast<f32>(Stacks);
        const f32 Theta = V * glm::pi<f32>();
        const f32 SinTheta = std::sin(Theta);
        const f32 CosTheta = std::cos(Theta);

        for (u32 Slice = 0; Slice <= Slices; ++Slice) {
            const f32 U = static_cast<f32>(Slice) / static_cast<f32>(Slices);
            const f32 Phi = U * glm::two_pi<f32>();
            const f32 SinPhi = std::sin(Phi);
            const f32 CosPhi = std::cos(Phi);

            const core::Vec3 Normal{SinTheta * SinPhi, CosTheta, SinTheta * CosPhi};
            Mesh.Vertices.push_back({.Position = Normal * Radius, .Normal = Normal, .Uv = {U, V}});
        }
    }

    const u32 RingStride = Slices + 1;
    for (u32 Stack = 0; Stack < Stacks; ++Stack) {
        for (u32 Slice = 0; Slice < Slices; ++Slice) {
            const u32 I0 = Stack * RingStride + Slice;
            const u32 I1 = (Stack + 1) * RingStride + Slice;
            const u32 I2 = (Stack + 1) * RingStride + (Slice + 1);
            const u32 I3 = Stack * RingStride + (Slice + 1);

            // CCW outward winding in right-handed space: T_theta x T_phi = outward normal.
            Mesh.Indices.insert(Mesh.Indices.end(), {I0, I1, I2, I0, I2, I3});
        }
    }
    return Mesh;
}

BuiltinPrimitiveMesh BuildPlane() {
    BuiltinPrimitiveMesh Mesh;
    AppendQuadFace(
        Mesh,
        {0.0f, 1.0f, 0.0f},
        {-HalfSizeM, 0.0f, HalfSizeM},
        {HalfSizeM, 0.0f, HalfSizeM},
        {HalfSizeM, 0.0f, -HalfSizeM},
        {-HalfSizeM, 0.0f, -HalfSizeM}
    );
    return Mesh;
}

BuiltinPrimitiveMesh BuildCapsule() {
    // One smooth profile: top hemisphere, straight part, bottom hemisphere. V follows the arc length.
    constexpr u32 HemisphereStacks = 8;
    constexpr f32 Radius = HalfSizeM;
    constexpr f32 HalfStraightM = HalfSizeM;
    const f32 QuarterArcM = glm::half_pi<f32>() * Radius;
    const f32 TotalLengthM = 2.0f * QuarterArcM + 2.0f * HalfStraightM;

    std::vector<ProfilePoint> Profile;
    Profile.reserve(static_cast<usize>(HemisphereStacks + 1) * 2);
    for (u32 Stack = 0; Stack <= HemisphereStacks; ++Stack) {
        const f32 Fraction = static_cast<f32>(Stack) / static_cast<f32>(HemisphereStacks);
        const f32 ThetaRad = Fraction * glm::half_pi<f32>();
        Profile.push_back({
            .RadiusM = Radius * std::sin(ThetaRad),
            .HeightM = HalfStraightM + Radius * std::cos(ThetaRad),
            .NormalRadial = std::sin(ThetaRad),
            .NormalUp = std::cos(ThetaRad),
            .V = Fraction * QuarterArcM / TotalLengthM,
        });
    }
    for (u32 Stack = 0; Stack <= HemisphereStacks; ++Stack) {
        const f32 Fraction = static_cast<f32>(Stack) / static_cast<f32>(HemisphereStacks);
        const f32 ThetaRad = glm::half_pi<f32>() + Fraction * glm::half_pi<f32>();
        Profile.push_back({
            .RadiusM = Radius * std::sin(ThetaRad),
            .HeightM = -HalfStraightM + Radius * std::cos(ThetaRad),
            .NormalRadial = std::sin(ThetaRad),
            .NormalUp = std::cos(ThetaRad),
            .V = (QuarterArcM + 2.0f * HalfStraightM + Fraction * QuarterArcM) / TotalLengthM,
        });
    }
    // The poles get exactly zero radius so their strips drop the degenerate triangles.
    Profile.front().RadiusM = 0.0f;
    Profile.back().RadiusM = 0.0f;

    BuiltinPrimitiveMesh Mesh;
    AppendLatheSurface(Mesh, Profile, LatheUvMapping::Wrapped);
    return Mesh;
}

BuiltinPrimitiveMesh BuildCylinder() {
    constexpr f32 R = HalfSizeM;
    constexpr f32 H = HalfSizeM;
    const std::array<ProfilePoint, 2> TopCap = {{
        {.RadiusM = 0.0f, .HeightM = H, .NormalRadial = 0.0f, .NormalUp = 1.0f},
        {.RadiusM = R, .HeightM = H, .NormalRadial = 0.0f, .NormalUp = 1.0f},
    }};
    const std::array<ProfilePoint, 2> Side = {{
        {.RadiusM = R, .HeightM = H, .NormalRadial = 1.0f, .NormalUp = 0.0f, .V = 0.0f},
        {.RadiusM = R, .HeightM = -H, .NormalRadial = 1.0f, .NormalUp = 0.0f, .V = 1.0f},
    }};
    const std::array<ProfilePoint, 2> BottomCap = {{
        {.RadiusM = R, .HeightM = -H, .NormalRadial = 0.0f, .NormalUp = -1.0f},
        {.RadiusM = 0.0f, .HeightM = -H, .NormalRadial = 0.0f, .NormalUp = -1.0f},
    }};

    BuiltinPrimitiveMesh Mesh;
    AppendLatheSurface(Mesh, TopCap, LatheUvMapping::PlanarCap);
    AppendLatheSurface(Mesh, Side, LatheUvMapping::Wrapped, 3.0f);
    AppendLatheSurface(Mesh, BottomCap, LatheUvMapping::PlanarCap);
    return Mesh;
}

BuiltinPrimitiveMesh BuildCone() {
    constexpr f32 R = HalfSizeM;
    constexpr f32 H = HalfSizeM;
    // Side normal is perpendicular to the slant (R across, 2H down): (2H, R) normalized in (radial, up).
    const f32 SlantLength = std::sqrt(4.0f * H * H + R * R);
    const f32 SideNormalRadial = 2.0f * H / SlantLength;
    const f32 SideNormalUp = R / SlantLength;
    const std::array<ProfilePoint, 2> Side = {{
        {.RadiusM = 0.0f, .HeightM = H, .NormalRadial = SideNormalRadial, .NormalUp = SideNormalUp, .V = 0.0f},
        {.RadiusM = R, .HeightM = -H, .NormalRadial = SideNormalRadial, .NormalUp = SideNormalUp, .V = 1.0f},
    }};
    const std::array<ProfilePoint, 2> BottomCap = {{
        {.RadiusM = R, .HeightM = -H, .NormalRadial = 0.0f, .NormalUp = -1.0f},
        {.RadiusM = 0.0f, .HeightM = -H, .NormalRadial = 0.0f, .NormalUp = -1.0f},
    }};

    BuiltinPrimitiveMesh Mesh;
    AppendLatheSurface(Mesh, Side, LatheUvMapping::Wrapped, 3.0f);
    AppendLatheSurface(Mesh, BottomCap, LatheUvMapping::PlanarCap);
    return Mesh;
}

BuiltinPrimitiveMesh BuildRamp() {
    // Low edge along -Z at the bottom, high edge along +Z at the top (facing +Z like a glTF model: after the turn in
    // BuildBuiltinPrimitiveMesh, walking forward goes uphill).
    constexpr f32 H = HalfSizeM;
    const core::Vec3 LowLeft{-H, -H, -H};
    const core::Vec3 LowRight{H, -H, -H};
    const core::Vec3 BackBottomLeft{-H, -H, H};
    const core::Vec3 BackBottomRight{H, -H, H};
    const core::Vec3 TopLeft{-H, H, H};
    const core::Vec3 TopRight{H, H, H};
    const std::array<core::Vec2, 4> QuadUvs = {{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}}};
    // Side triangles: U along +Z, V up, so the checker lines up with the slope and the back face.
    const std::array<core::Vec2, 3> SideUvs = {{{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}}};

    BuiltinPrimitiveMesh Mesh;
    const core::Vec3 SlopeNormal = glm::normalize(core::Vec3{0.0f, 1.0f, -1.0f});
    AppendFlatPolygon(Mesh, SlopeNormal, std::array{LowLeft, LowRight, TopRight, TopLeft}, QuadUvs);
    AppendFlatPolygon(
        Mesh,
        {0.0f, 0.0f, 1.0f},
        std::array{BackBottomRight, BackBottomLeft, TopLeft, TopRight},
        QuadUvs
    );
    AppendFlatPolygon(
        Mesh,
        {0.0f, -1.0f, 0.0f},
        std::array{LowLeft, LowRight, BackBottomRight, BackBottomLeft},
        QuadUvs
    );
    AppendFlatPolygon(Mesh, {1.0f, 0.0f, 0.0f}, std::array{LowRight, BackBottomRight, TopRight}, SideUvs);
    AppendFlatPolygon(Mesh, {-1.0f, 0.0f, 0.0f}, std::array{LowLeft, BackBottomLeft, TopLeft}, SideUvs);
    return Mesh;
}

}  // namespace

bool IsBuiltinPrimitiveMeshPath(std::string_view MeshAssetPath) noexcept {
    for (const std::string_view Path : BuiltinPrimitiveMeshPaths) {
        if (Path == MeshAssetPath) {
            return true;
        }
    }
    return false;
}

namespace {

BuiltinPrimitiveMesh BuildFacingPositiveZ(std::string_view MeshAssetPath) {
    if (MeshAssetPath == BuiltinBoxMeshPath) {
        return BuildBox();
    }
    if (MeshAssetPath == BuiltinSphereMeshPath) {
        return BuildSphere();
    }
    if (MeshAssetPath == BuiltinPlaneMeshPath) {
        return BuildPlane();
    }
    if (MeshAssetPath == BuiltinCapsuleMeshPath) {
        return BuildCapsule();
    }
    if (MeshAssetPath == BuiltinCylinderMeshPath) {
        return BuildCylinder();
    }
    if (MeshAssetPath == BuiltinConeMeshPath) {
        return BuildCone();
    }
    if (MeshAssetPath == BuiltinRampMeshPath) {
        return BuildRamp();
    }
    return {};
}

}  // namespace

BuiltinPrimitiveMesh BuildBuiltinPrimitiveMesh(std::string_view MeshAssetPath) {
    // The shapes above are written facing +Z, as glTF models are; like every cooked model they turn 180 degrees about
    // +Y to face the engine's forward (core::Axis::Forward, AGENTS.md rule `axis-convention`).
    BuiltinPrimitiveMesh Mesh = BuildFacingPositiveZ(MeshAssetPath);
    for (BuiltinPrimitiveVertex& Vertex : Mesh.Vertices) {
        Vertex.Position = core::Vec3{0.0f - Vertex.Position.x, Vertex.Position.y, 0.0f - Vertex.Position.z};
        Vertex.Normal = core::Vec3{0.0f - Vertex.Normal.x, Vertex.Normal.y, 0.0f - Vertex.Normal.z};
    }
    return Mesh;
}

}  // namespace plana::asset
