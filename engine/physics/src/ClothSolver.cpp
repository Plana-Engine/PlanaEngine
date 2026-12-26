#include "plana/physics/ClothSolver.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <ranges>
#include <utility>

#include "JoltGlobalTypes.h"
#include "JoltHeaders.h"
#include "plana/core/Assert.h"

namespace plana::physics {

namespace {

constexpr f32 ClothThicknessM = 0.006f;
constexpr f32 ClothMassKg = 0.6f;
constexpr f32 StretchCompliance = 1.0e-6f;
constexpr f32 ShearCompliance = 1.0e-5f;
constexpr f32 BendCompliance = 100.0f;
constexpr f32 MaxStretch = 1.03f;
constexpr u32 SolverIterations = 6;
// How far a vertex may leave its place on the bones, as a share of the cloth it hangs by.
constexpr f32 FreedomShare = 0.5f;
constexpr f32 MaxFreedomM = 0.25f;
// How far a vertex may sink towards the body, where other clothes are.
constexpr f32 MaxSinkM = 0.01f;
constexpr f32 SinkStopRadiusM = 0.4f;
// The cloth stays this far off what is under it, or less where it lies closer in the bind pose.
constexpr f32 UnderlayGapM = 0.012f;
constexpr f32 UnderlayReachM = 0.12f;
constexpr f32 DeepestUnderlayM = 0.06f;
constexpr f32 FacesUnderlay = 0.7f;

[[nodiscard]] core::Vec3 BindPositionM(const asset::ClothVertexBinary& Vertex) noexcept {
    return core::Vec3{Vertex.PositionM[0], Vertex.PositionM[1], Vertex.PositionM[2]};
}

[[nodiscard]] core::Mat4 BlendJoints(
    const asset::SkinnedVertexBinary& Skin,
    std::span<const core::Mat4> SkinningMatrices
) {
    core::Mat4 Blended{0.0f};
    for (usize Influence = 0; Influence < Skin.JointIndices.size(); ++Influence) {
        const f32 Weight = static_cast<f32>(Skin.WeightsUnorm16[Influence]) / 65535.0f;
        Blended += SkinningMatrices[Skin.JointIndices[Influence]] * Weight;
    }
    return Blended;
}

[[nodiscard]] JPH::Vec3 ToJolt(const core::Vec3& Vector) noexcept {
    return {Vector.x, Vector.y, Vector.z};
}

[[nodiscard]] core::Vec3 FromJolt(JPH::Vec3Arg Vector) noexcept {
    return core::Vec3{Vector.GetX(), Vector.GetY(), Vector.GetZ()};
}

[[nodiscard]] JPH::Mat44 ToJolt(const core::Mat4& Matrix) noexcept {
    const auto Column = [&Matrix](i32 Index) {
        return JPH::Vec4{Matrix[Index][0], Matrix[Index][1], Matrix[Index][2], Matrix[Index][3]};
    };
    return {Column(0), Column(1), Column(2), Column(3)};
}

// The axes of a triangle: along its first side, across it and out of it.
[[nodiscard]] core::Mat3 TriangleAxes(const core::Vec3& A, const core::Vec3& B, const core::Vec3& C) {
    const core::Vec3 Along = core::SafeNormalize(B - A, core::Axis::Right);
    const core::Vec3 Out = core::SafeNormalize(glm::cross(B - A, C - A), core::Axis::Up);
    return {Along, glm::cross(Out, Along), Out};
}

class OneLayer final : public JPH::BroadPhaseLayerInterface {
public:
    [[nodiscard]] JPH::uint GetNumBroadPhaseLayers() const override {
        return 1;
    }
    [[nodiscard]] JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer) const override {
        return JPH::BroadPhaseLayer(0);
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    [[nodiscard]] const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer) const override {
        return "cloth";
    }
#endif
};

[[nodiscard]] JPH::Ref<JPH::Shape> MakeCapsule(const ClothCollider& Collider) {
    const core::Vec3 Along = Collider.EndM - Collider.StartM;
    const f32 LengthM = glm::length(Along);
    const JPH::ShapeSettings::ShapeResult Tapered = LengthM > 1e-3f
        ? JPH::TaperedCapsuleShapeSettings(LengthM * 0.5f, Collider.EndRadiusM, Collider.StartRadiusM).Create()
        : JPH::ShapeSettings::ShapeResult{};
    if (!Tapered.IsValid()) {
        return new JPH::SphereShape(std::max({Collider.StartRadiusM, Collider.EndRadiusM, 1e-3f}));
    }
    return Tapered.Get();
}

struct ClothShape {
    JPH::Ref<JPH::SoftBodySharedSettings> Settings;
    // The triangles that may come to lie over each point of the underlay.
    std::vector<std::vector<u32>> FacesOverUnderlay;
    // From each triangle's axes in the bind pose to the model's.
    std::vector<core::Mat3> InverseTriangleAxes;
};

[[nodiscard]] std::vector<std::vector<u32>> ListFacesOverUnderlay(const asset::ClothAssetData& Cloth) {
    std::vector<std::vector<u32>> Faces(Cloth.Underlay.size());
    for (usize Index = 0; Index < Faces.size(); ++Index) {
        const std::array<f32, 3>& Under = Cloth.Underlay[Index].PositionM;
        for (u32 Face = 0; Face < Cloth.Indices.size() / 3u; ++Face) {
            const auto CornerM = [&](u32 Corner) {
                return BindPositionM(Cloth.Vertices[Cloth.Indices[Face * 3u + Corner]]);
            };
            const core::Vec3 MiddleM = (CornerM(0) + CornerM(1) + CornerM(2)) / 3.0f;
            if (glm::distance(MiddleM, core::Vec3{Under[0], Under[1], Under[2]}) < UnderlayReachM) {
                Faces[Index].push_back(Face);
            }
        }
    }
    return Faces;
}

[[nodiscard]] ClothShape MakeClothShape(const asset::SkeletonAssetData& Skeleton) {
    const asset::ClothAssetData& Cloth = Skeleton.Cloth;
    ClothShape Shape{
        .Settings = new JPH::SoftBodySharedSettings,
        .FacesOverUnderlay = ListFacesOverUnderlay(Cloth),
        .InverseTriangleAxes = {}
    };
    JPH::SoftBodySharedSettings& Settings = *Shape.Settings;
    const f32 InverseVertexMass = static_cast<f32>(Cloth.Vertices.size()) / ClothMassKg;
    for (u32 Index = 0; Index < Cloth.Vertices.size(); ++Index) {
        const asset::ClothVertexBinary& Vertex = Cloth.Vertices[Index];
        const core::Vec3 PositionM = BindPositionM(Vertex);
        const bool IsSewn = Vertex.HangingLengthM <= 0.0f;
        Settings.mVertices.emplace_back(
            JPH::Float3(PositionM.x, PositionM.y, PositionM.z),
            JPH::Float3(0.0f, 0.0f, 0.0f),
            IsSewn ? 0.0f : InverseVertexMass
        );
        JPH::SoftBodySharedSettings::Skinned
            Skinned(Index, std::min(Vertex.HangingLengthM * FreedomShare, MaxFreedomM), MaxSinkM, SinkStopRadiusM);
        // Jolt reads the weights up to the first 0.
        usize Used = 0;
        for (const auto& [Joint, Weight] : std::views::zip(Vertex.Skin.JointIndices, Vertex.Skin.WeightsUnorm16)) {
            if (Weight > 0u) {
                Skinned.mWeights[Used] = {Joint, static_cast<f32>(Weight) / 65535.0f};
                ++Used;
            }
        }
        Settings.mSkinnedConstraints.push_back(Skinned);
    }
    for (usize First = 0; First < Cloth.Indices.size(); First += 3) {
        const std::array Corners{Cloth.Indices[First], Cloth.Indices[First + 1], Cloth.Indices[First + 2]};
        Settings.AddFace({Corners[0], Corners[1], Corners[2]});
        Shape.InverseTriangleAxes.push_back(
            glm::transpose(TriangleAxes(
                BindPositionM(Cloth.Vertices[Corners[0]]),
                BindPositionM(Cloth.Vertices[Corners[1]]),
                BindPositionM(Cloth.Vertices[Corners[2]])
            ))
        );
    }
    for (u32 Joint = 0; Joint < Skeleton.Joints.size(); ++Joint) {
        Settings.mInvBindMatrices.emplace_back(Joint, JPH::Mat44::sIdentity());
    }
    const JPH::SoftBodySharedSettings::VertexAttributes Attributes(
        StretchCompliance,
        ShearCompliance,
        BendCompliance,
        JPH::SoftBodySharedSettings::ELRAType::GeodesicDistance,
        MaxStretch
    );
    Settings.CreateConstraints(&Attributes, 1, JPH::SoftBodySharedSettings::EBendType::Dihedral);
    Settings.CalculateSkinnedConstraintNormals();
    Settings.Optimize();
    return Shape;
}

// A small physics world that holds the body of one character while it is stepped.
struct ClothWorker {
    OneLayer Layers;
    JPH::ObjectVsBroadPhaseLayerFilter LayerFilter;
    JPH::ObjectLayerPairFilter PairFilter;
    JPH::TempAllocatorMalloc Allocator;
    JPH::PhysicsSystem System;
    std::vector<JPH::BodyID> Capsules;
    JPH::Body* Cloth = nullptr;

    ClothWorker(const JPH::SoftBodySharedSettings& Settings, std::span<const ClothCollider> Colliders) {
        const auto BodyCount = static_cast<JPH::uint>(Colliders.size() + 1u);
        System.Init(BodyCount, 0, BodyCount, BodyCount, Layers, LayerFilter, PairFilter);
        JPH::BodyInterface& Bodies = System.GetBodyInterfaceNoLock();
        for (const ClothCollider& Collider : Colliders) {
            Capsules.push_back(Bodies.CreateAndAddBody(
                JPH::BodyCreationSettings(
                    MakeCapsule(Collider),
                    JPH::RVec3::sZero(),
                    JPH::Quat::sIdentity(),
                    JPH::EMotionType::Kinematic,
                    0
                ),
                JPH::EActivation::DontActivate
            ));
        }
        JPH::SoftBodyCreationSettings Creation(&Settings, JPH::RVec3::sZero(), JPH::Quat::sIdentity(), 0);
        Creation.mNumIterations = SolverIterations;
        Creation.mUpdatePosition = false;
        Creation.mAllowSleeping = false;
        Creation.mVertexRadius = ClothThicknessM;
        Cloth = Bodies.CreateSoftBody(Creation);
        PLANA_ASSERT(Cloth != nullptr);
        Bodies.AddBody(Cloth->GetID(), JPH::EActivation::DontActivate);
    }

    ~ClothWorker() {
        JPH::BodyInterface& Bodies = System.GetBodyInterfaceNoLock();
        for (const JPH::BodyID Capsule : Capsules) {
            Bodies.RemoveBody(Capsule);
            Bodies.DestroyBody(Capsule);
        }
        const JPH::BodyID ClothId = Cloth->GetID();
        Bodies.RemoveBody(ClothId);
        Bodies.DestroyBody(ClothId);
    }

    ClothWorker(const ClothWorker&) = delete;
    ClothWorker& operator=(const ClothWorker&) = delete;

    void PlaceCapsules(std::span<const ClothCollider> Colliders, const ClothStepInput& Input) {
        JPH::BodyInterface& Bodies = System.GetBodyInterfaceNoLock();
        for (usize Index = 0; Index < Colliders.size(); ++Index) {
            const ClothCollider& Collider = Colliders[Index];
            const core::Mat4& Joint = Input.ModelMatrices[Collider.Joint];
            const core::Vec3 StartM = Input.EntityRotation * core::Vec3{Joint * core::Vec4{Collider.StartM, 1.0f}};
            const core::Vec3 EndM = Input.EntityRotation * core::Vec3{Joint * core::Vec4{Collider.EndM, 1.0f}};
            const core::Vec3 Along = core::SafeNormalize(EndM - StartM, core::Axis::Up);
            const JPH::Quat Rotation = JPH::Quat::sFromTo(JPH::Vec3::sAxisY(), ToJolt(Along));
            Bodies.SetPositionAndRotation(
                Capsules[Index],
                JPH::RVec3(ToJolt((StartM + EndM) * 0.5f)),
                Rotation,
                JPH::EActivation::DontActivate
            );
        }
    }
};

}  // namespace

void FollowBones(
    const asset::ClothAssetData& Cloth,
    std::span<const core::Mat4> SkinningMatrices,
    std::span<core::Mat4> OutClothMatrices
) {
    PLANA_ASSERT(OutClothMatrices.size() == Cloth.Vertices.size());
    for (usize Index = 0; Index < Cloth.Vertices.size(); ++Index) {
        OutClothMatrices[Index] = BlendJoints(Cloth.Vertices[Index].Skin, SkinningMatrices);
    }
}

struct ClothSolver::ImplState {
    asset::SkeletonAssetPtr Skeleton;
    std::vector<ClothCollider> Colliders;
    ClothShape Shape;
    std::mutex Mutex;
    std::vector<std::unique_ptr<ClothWorker>> FreeWorkers;

    [[nodiscard]] std::unique_ptr<ClothWorker> TakeWorker() {
        {
            const std::scoped_lock Lock(Mutex);
            if (!FreeWorkers.empty()) {
                std::unique_ptr<ClothWorker> Worker = std::move(FreeWorkers.back());
                FreeWorkers.pop_back();
                return Worker;
            }
        }
        return std::make_unique<ClothWorker>(*Shape.Settings, Colliders);
    }

    void GiveBack(std::unique_ptr<ClothWorker> Worker) {
        const std::scoped_lock Lock(Mutex);
        FreeWorkers.push_back(std::move(Worker));
    }

    void KeepOverUnderlay(const ClothStepInput& Input, ClothState& InOut) const {
        const asset::ClothAssetData& Cloth = Skeleton->Cloth;
        for (usize Index = 0; Index < Cloth.Underlay.size(); ++Index) {
            const asset::ClothUnderlayBinary& Under = Cloth.Underlay[Index];
            const core::Mat4 Placed = BlendJoints(Under.Skin, Input.SkinningMatrices);
            const core::Vec4 BindM{Under.PositionM[0], Under.PositionM[1], Under.PositionM[2], 1.0f};
            const core::Vec4 BindNormal{Under.Normal[0], Under.Normal[1], Under.Normal[2], 0.0f};
            const core::Vec3 PlaceM = Input.EntityRotation * core::Vec3{Placed * BindM};
            const core::Vec3 Out =
                Input.EntityRotation * core::SafeNormalize(core::Vec3{Placed * BindNormal}, core::Axis::Up);
            const f32 GapM = std::min(Under.GapM, UnderlayGapM);
            for (const u32 Face : Shape.FacesOverUnderlay[Index]) {
                const std::span Corners = std::span(Cloth.Indices).subspan(static_cast<usize>(Face) * 3u, 3u);
                const core::Vec3& A = InOut.PositionsM[Corners[0]];
                const core::Vec3& B = InOut.PositionsM[Corners[1]];
                const core::Vec3& C = InOut.PositionsM[Corners[2]];
                const core::TrianglePlaneHit Hit = core::CrossTriangle(PlaceM, Out, A, B, C);
                const bool IsOver = Hit.IsInside() && Hit.Along < GapM && Hit.Along > -DeepestUnderlayM;
                if (!IsOver || glm::dot(TriangleAxes(A, B, C)[2], Out) < FacesUnderlay) {
                    continue;
                }
                std::array Shares{1.0f - Hit.U - Hit.V, Hit.U, Hit.V};
                f32 Give = 0.0f;
                for (usize Corner = 0; Corner < 3; ++Corner) {
                    if (Cloth.Vertices[Corners[Corner]].HangingLengthM <= 0.0f) {
                        Shares[Corner] = 0.0f;
                    }
                    Give += Shares[Corner] * Shares[Corner];
                }
                const f32 PushM = std::min((GapM - Hit.Along) / std::max(Give, 1e-3f), DeepestUnderlayM);
                for (usize Corner = 0; Corner < 3; ++Corner) {
                    core::Vec3& VelocityMps = InOut.VelocitiesMps[Corners[Corner]];
                    InOut.PositionsM[Corners[Corner]] += Out * (PushM * Shares[Corner]);
                    VelocityMps -= Out * (std::min(glm::dot(VelocityMps, Out), 0.0f) * Shares[Corner]);
                }
            }
        }
    }

    // Turns each vertex with the triangles around it, so that the surface between the vertices bends smoothly.
    void WriteMatrices(const ClothStepInput& Input, const ClothState& State, std::span<core::Mat4> Out) const {
        const asset::ClothAssetData& Cloth = Skeleton->Cloth;
        std::vector<core::Quat> Turns(Cloth.Vertices.size(), core::Quat{0.0f, 0.0f, 0.0f, 0.0f});
        for (usize Face = 0; Face < Shape.InverseTriangleAxes.size(); ++Face) {
            const std::span Corners = std::span(Cloth.Indices).subspan(static_cast<usize>(Face) * 3u, 3u);
            const core::Vec3& A = State.PositionsM[Corners[0]];
            const core::Vec3& B = State.PositionsM[Corners[1]];
            const core::Vec3& C = State.PositionsM[Corners[2]];
            const core::Quat Turn = glm::quat_cast(TriangleAxes(A, B, C) * Shape.InverseTriangleAxes[Face]) *
                glm::length(glm::cross(B - A, C - A));
            for (const u32 Corner : Corners) {
                Turns[Corner] += glm::dot(Turns[Corner], Turn) < 0.0f ? -Turn : Turn;
            }
        }
        // A sharp fold would push what lies off the cloth, such as its lining, through it.
        std::vector<core::Quat> Smooth(Turns.size(), core::Quat{0.0f, 0.0f, 0.0f, 0.0f});
        for (usize First = 0; First < Cloth.Indices.size(); First += 3) {
            const std::span Corners = std::span(Cloth.Indices).subspan(First, 3u);
            for (const u32 To : Corners) {
                for (const u32 From : Corners) {
                    const core::Quat Turn = core::SafeNormalizeQuat(Turns[From]);
                    Smooth[To] += glm::dot(Smooth[To], Turn) < 0.0f ? -Turn : Turn;
                }
            }
        }
        const core::Quat ToModel = glm::conjugate(Input.EntityRotation);
        for (usize Index = 0; Index < Cloth.Vertices.size(); ++Index) {
            const asset::ClothVertexBinary& Vertex = Cloth.Vertices[Index];
            if (Vertex.HangingLengthM <= 0.0f || glm::dot(Smooth[Index], Smooth[Index]) < 1e-16f) {
                Out[Index] = BlendJoints(Vertex.Skin, Input.SkinningMatrices);
                continue;
            }
            const core::Mat3 Turn = glm::mat3_cast(ToModel * glm::normalize(Smooth[Index]));
            const core::Vec3 PlaceM = ToModel * State.PositionsM[Index] - Turn * BindPositionM(Vertex);
            Out[Index] = core::Mat4{Turn};
            Out[Index][3] = core::Vec4{PlaceM, 1.0f};
        }
    }
};

ClothSolver::ClothSolver(asset::SkeletonAssetPtr InSkeleton, std::vector<ClothCollider> InColliders)
    : Impl(std::make_unique<ImplState>()) {
    AcquireJoltGlobalTypes();
    Impl->Skeleton = std::move(InSkeleton);
    Impl->Colliders = std::move(InColliders);
    Impl->Shape = MakeClothShape(*Impl->Skeleton);
}

ClothSolver::~ClothSolver() {
    Impl.reset();
    ReleaseJoltGlobalTypes();
}

void ClothSolver::Step(
    const ClothStepInput& Input,
    ClothState& InOutState,
    std::span<core::Mat4> OutClothMatrices
) const {
    const usize VertexCount = Impl->Skeleton->Cloth.Vertices.size();
    const usize JointCount = Impl->Skeleton->Joints.size();
    PLANA_ASSERT(OutClothMatrices.size() == VertexCount && Input.SkinningMatrices.size() == JointCount);
    PLANA_ASSERT(Input.ModelMatrices.size() == JointCount);

    const auto ToWorldAxes =
        [&](std::span<const core::Mat4> Matrices, const core::Quat& Rotation, const core::Vec3& MoveM) {
            const core::Mat4 Entity = glm::translate(core::Mat4{1.0f}, MoveM) * glm::mat4_cast(Rotation);
            JPH::Array<JPH::Mat44> Placed;
            Placed.reserve(Matrices.size());
            for (const core::Mat4& Matrix : Matrices) {
                Placed.push_back(ToJolt(Entity * Matrix));
            }
            return Placed;
        };
    const bool Starts = InOutState.PositionsM.size() != VertexCount || InOutState.HeldBy.size() != JointCount;
    const JPH::Array<JPH::Mat44> Now = ToWorldAxes(Input.SkinningMatrices, Input.EntityRotation, core::Vec3{0.0f});
    const JPH::Array<JPH::Mat44> Before =
        Starts ? Now : ToWorldAxes(InOutState.HeldBy, InOutState.EntityRotation, -Input.EntityMoveM);

    std::unique_ptr<ClothWorker> Worker = Impl->TakeWorker();
    JPH::Body& Body = *Worker->Cloth;
    auto& Motion = *static_cast<JPH::SoftBodyMotionProperties*>(Body.GetMotionProperties());
    const JPH::RMat44 Center = Body.GetCenterOfMassTransform();
    const auto Joints = static_cast<JPH::uint>(JointCount);
    Motion.SkinVertices(Center, Before.data(), Joints, Starts, Worker->Allocator);
    if (!Starts) {
        for (usize Index = 0; Index < VertexCount; ++Index) {
            JPH::SoftBodyVertex& Vertex = Motion.GetVertices()[Index];
            Vertex.mPosition = ToJolt(InOutState.PositionsM[Index] - Input.EntityMoveM);
            Vertex.mPreviousPosition = Vertex.mPosition;
            Vertex.mVelocity = ToJolt(InOutState.VelocitiesMps[Index]);
        }
    }
    Motion.SkinVertices(Center, Now.data(), Joints, false, Worker->Allocator);
    Worker->PlaceCapsules(Impl->Colliders, Input);

    // Air pushes on a surface, not along it.
    const f32 Dragged = 1.0f - std::exp(-Input.AirDragPerSec * Input.DeltaSec);
    const auto Normals = Motion.GetSkinnedVertexNormals();
    for (usize Index = 0; Index < VertexCount; ++Index) {
        JPH::SoftBodyVertex& Vertex = Motion.GetVertices()[Index];
        if (Vertex.mInvMass > 0.0f) {
            const JPH::Vec3 Normal = Normals[static_cast<int>(Index)];
            const JPH::Vec3 Against = ToJolt(Input.WindMps) - Vertex.mVelocity;
            Vertex.mVelocity += Normal * (Normal.Dot(Against) * Dragged) + Against * (0.2f * Dragged);
        }
    }
    Motion.SetSkinnedMaxDistanceMultiplier(Input.FreedomScale);
    Worker->System.SetGravity(ToJolt(Input.GravityMps2));
    Motion.CustomUpdate(Input.DeltaSec, Body, Worker->System);

    InOutState.PositionsM.resize(VertexCount);
    InOutState.VelocitiesMps.resize(VertexCount);
    for (usize Index = 0; Index < VertexCount; ++Index) {
        const JPH::SoftBodyVertex& Vertex = Motion.GetVertices()[Index];
        InOutState.PositionsM[Index] = FromJolt(Vertex.mPosition);
        InOutState.VelocitiesMps[Index] = FromJolt(Vertex.mVelocity);
    }
    Impl->KeepOverUnderlay(Input, InOutState);
    InOutState.HeldBy.assign(Input.SkinningMatrices.begin(), Input.SkinningMatrices.end());
    InOutState.EntityRotation = Input.EntityRotation;
    Impl->GiveBack(std::move(Worker));
    Impl->WriteMatrices(Input, InOutState, OutClothMatrices);
}

}  // namespace plana::physics
