#pragma once

// Text fingerprint of a Runtime's simulation state, shared by the determinism tests (TestCaptureDeterminism.cpp,
// TestSystemOrderShuffle.cpp): two runs ended in the same state when their fingerprints are equal strings.

#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::test {

// Every reflected Inspectable field of every live entity and of every game resource (persistent fields and derived
// telemetry such as velocities and animator state) plus each entity's evaluated model-space pose, which carries the
// hidden animation and SpringBone state. nlohmann prints floats as shortest round-trip text, so equal strings mean
// bit-equal values.
[[nodiscard]] inline std::string FingerprintSimulationState(const runtime::Runtime& Engine) {
    const world::World& SimWorld = Engine.GetWorld();
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        core::Json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFlags::Inspectable);
        const std::span<const core::Mat4> Pose = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Entity);
        if (!Pose.empty()) {
            std::vector<u32> PoseBits(Pose.size() * 16u);
            std::memcpy(PoseBits.data(), Pose.data(), PoseBits.size() * sizeof(u32));
            EntityJson["pose_bits"] = std::move(PoseBits);
        }
        Entities.PushBack(std::move(EntityJson));
    }
    const core::Json State{
        {"entities", std::move(Entities)},
        {"game_resources", SimWorld.SerializeGameResources()},
    };
    return core::ToCompactJsonText(State);
}

// Checks two fingerprints are equal; on a difference the failure shows the first differing entities and fields as a
// JSON Patch (Expected -> Actual) instead of two long strings.
inline void CheckFingerprintsEqual(const std::string& Expected, const std::string& Actual, std::string_view What) {
    REQUIRE_FALSE(Expected.empty());
    const bool Identical = (Expected == Actual);
    if (!Identical) {
        const core::Json Patch = nlohmann::json::diff(nlohmann::json::parse(Expected), nlohmann::json::parse(Actual));
        const std::string PatchText = core::ToCompactJsonText(Patch);
        INFO(What << ": first differences (JSON Patch): " << PatchText.substr(0, 2000));
        CHECK(Identical);
    }
}

}  // namespace plana::test
