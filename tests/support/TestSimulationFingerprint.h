#pragma once

// Text fingerprint of a Runtime's simulation state, shared by the determinism tests (TestCaptureDeterminism.cpp,
// TestSystemOrderShuffle.cpp): two runs ended in the same state when their fingerprints are equal strings.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <format>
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
// hidden animation and SpringBone state. ToCompactJsonText prints floats as shortest round-trip text, so equal strings
// mean bit-equal values.
[[nodiscard]] inline std::string FingerprintSimulationState(const runtime::Runtime& Engine) {
    const world::World& SimWorld = Engine.GetWorld();
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        core::Json EntityJson = SimWorld.SerializeEntity(Entity, core::FieldFlags::Inspectable);
        const std::span<const core::Mat4> Pose = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Entity);
        if (!Pose.empty()) {
            std::vector<u32> PoseBits(Pose.size() * 16u);
            std::memcpy(PoseBits.data(), Pose.data(), PoseBits.size() * sizeof(u32));
            EntityJson["pose_bits"] = PoseBits;
        }
        Entities.PushBack(std::move(EntityJson));
    }
    const core::Json State{
        {"entities", std::move(Entities)},
        {"game_resources", SimWorld.SerializeGameResources()},
    };
    return core::ToCompactJsonText(State);
}

// Appends "path: expected -> actual" for each differing leaf under Path, up to Limit lines.
inline void AppendJsonDifferences(
    const core::Json& Expected,
    const core::Json& Actual,
    const std::string& Path,
    usize Limit,
    std::vector<std::string>& OutLines
) {
    if (OutLines.size() >= Limit || Expected == Actual) {
        return;
    }
    if (Expected.IsObject() && Actual.IsObject()) {
        for (const auto& [Key, Value] : Expected.Members()) {
            AppendJsonDifferences(Value, Actual[Key], std::format("{}/{}", Path, Key), Limit, OutLines);
        }
        for (const auto& [Key, Value] : Actual.Members()) {
            if (!Expected.Contains(Key)) {
                AppendJsonDifferences(core::Json{}, Value, std::format("{}/{}", Path, Key), Limit, OutLines);
            }
        }
        return;
    }
    if (Expected.IsArray() && Actual.IsArray()) {
        const usize Count = std::max(Expected.Size(), Actual.Size());
        for (usize Index = 0; Index < Count; ++Index) {
            AppendJsonDifferences(Expected[Index], Actual[Index], std::format("{}/{}", Path, Index), Limit, OutLines);
        }
        return;
    }
    OutLines.push_back(
        std::format("{}: {} -> {}", Path, core::ToCompactJsonText(Expected), core::ToCompactJsonText(Actual))
    );
}

// Checks two fingerprints are equal; on a difference the failure lists the first differing fields (path: expected ->
// actual) instead of two long strings.
inline void CheckFingerprintsEqual(const std::string& Expected, const std::string& Actual, std::string_view What) {
    REQUIRE_FALSE(Expected.empty());
    const bool Identical = (Expected == Actual);
    if (!Identical) {
        std::vector<std::string> Lines;
        AppendJsonDifferences(
            core::Json::Parse(Expected).value_or(core::Json{}),
            core::Json::Parse(Actual).value_or(core::Json{}),
            "",
            20,
            Lines
        );
        std::string Differences;
        for (const std::string& Line : Lines) {
            Differences += Line;
            Differences += '\n';
        }
        INFO(What << ": first differences:\n" << Differences);
        CHECK(Identical);
    }
}

}  // namespace plana::test
