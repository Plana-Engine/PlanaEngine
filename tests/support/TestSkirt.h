#pragma once

#include <cmath>
#include <numbers>
#include <string>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/cooker/ClothCooker.h"
#include "plana/core/Math.h"

namespace plana::test {

// A tube around the hips from 1.0 m down to 0.4 m, moved by one spring bone strand per StrandCount-th of its round. Its
// top row is sewn to the hips.
struct Skirt {
    static constexpr u32 Rows = 7;
    static constexpr f32 TopM = 1.0f;
    static constexpr f32 HemM = 0.4f;
    static constexpr f32 RadiusM = 0.2f;

    asset::SkeletonAssetData Skeleton;
    asset::HumanoidAvatarData Avatar;
    std::vector<asset::PbrStaticVertex> Vertices;
    std::vector<asset::SkinnedVertexBinary> Skin;
    std::vector<u32> Indices;

    explicit Skirt(u32 StrandCount, const char* StrandParent = "Hips") {
        AddJoint("Hips", -1, {0.0f, TopM, 0.0f}, asset::HumanoidBoneId::Hips);
        AddJoint("Head", 0, {0.0f, 1.5f, 0.0f}, asset::HumanoidBoneId::Head);
        const i32 Parent = Skeleton.FindJointIndexByName(StrandParent);
        for (u32 Strand = 0; Strand < StrandCount; ++Strand) {
            const f32 Angle = AngleRad(Strand, StrandCount);
            const core::Vec3 At{std::cos(Angle) * RadiusM, TopM, std::sin(Angle) * RadiusM};
            const auto Joint = static_cast<i32>(Skeleton.Joints.size());
            AddJoint("Strand" + std::to_string(Strand), Parent, At);
            AddJoint("StrandEnd" + std::to_string(Strand), Joint, At - core::Vec3{0.0f, TopM - HemM, 0.0f});
            asset::SpringBoneSpringDescription& Spring = Avatar.SpringBones.Springs.emplace_back();
            Spring.Joints.push_back(
                {.JointName = Skeleton.Joints[static_cast<usize>(Joint)].Name, .JointIndex = Joint}
            );
        }
        const u32 Columns = StrandCount * 4u;
        for (u32 Row = 0; Row < Rows; ++Row) {
            for (u32 Column = 0; Column < Columns; ++Column) {
                const f32 Angle = AngleRad(Column, Columns);
                const core::Vec3 Out{std::cos(Angle), 0.0f, std::sin(Angle)};
                const f32 Down = static_cast<f32>(Row) / static_cast<f32>(Rows - 1u);
                const core::Vec3 At = Out * RadiusM + core::Vec3{0.0f, glm::mix(TopM, HemM, Down), 0.0f};
                Vertices.push_back({.Position = {At.x, At.y, At.z}, .Normal = {Out.x, Out.y, Out.z}});
                const auto Joint = Row == 0u ? 0u : 2u + 2u * (((Column + 2u) / 4u) % StrandCount);
                Skin.push_back({.JointIndices = {static_cast<u16>(Joint), 0, 0, 0}});
                if (Row > 0u) {
                    const u32 Next = (Column + 1u) % Columns;
                    const u32 Above = (Row - 1u) * Columns;
                    const u32 Here = Row * Columns;
                    Indices.insert(
                        Indices.end(),
                        {Above + Column, Here + Next, Here + Column, Above + Column, Above + Next, Here + Next}
                    );
                }
            }
        }
    }

    [[nodiscard]] asset::ClothAssetData Cook() {
        const cooker::ClothSourceMesh Mesh{.Vertices = Vertices, .Indices = Indices, .Skin = Skin};
        return cooker::CookCloth(Skeleton, Avatar, {&Mesh, 1});
    }

private:
    static f32 AngleRad(u32 Index, u32 Count) {
        return 2.0f * std::numbers::pi_v<f32> * static_cast<f32>(Index) / static_cast<f32>(Count);
    }

    void AddJoint(
        std::string Name,
        i32 Parent,
        const core::Vec3& ModelM,
        asset::HumanoidBoneId Bone = asset::HumanoidBoneId::Invalid
    ) {
        const core::Vec3 ParentM = Parent < 0
            ? core::Vec3{0.0f}
            : -core::Vec3{Skeleton.Joints[static_cast<usize>(Parent)].InverseBindMatrix[3]};
        if (Bone != asset::HumanoidBoneId::Invalid) {
            Avatar.Bones[static_cast<usize>(Bone)] = {
                .JointIndex = static_cast<i32>(Skeleton.Joints.size()),
                .JointName = Name,
            };
        }
        Skeleton.Joints.push_back({
            .Name = std::move(Name),
            .ParentIndex = Parent,
            .BindTranslation = ModelM - ParentM,
            .InverseBindMatrix = glm::translate(core::Mat4{1.0f}, -ModelM),
        });
    }
};

}  // namespace plana::test
