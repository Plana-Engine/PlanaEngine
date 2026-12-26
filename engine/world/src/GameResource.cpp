#include "plana/world/GameResource.h"

#include <format>
#include <utility>
#include <vector>

#include "plana/world/World.h"

namespace plana::world {

core::Json World::SerializeGameResources(core::FieldFilter Filter) const {
    core::Json Result = core::Json::MakeObject();
    for (const GameResourceSlot& Slot : GameResources) {
        // A resource with no field to keep, such as one that only a screen shows, is left out.
        if (core::Json Kept = Slot.Descriptor->ToJson(Slot.Find(*this), Filter); !Kept.IsEmpty()) {
            Result[Slot.Descriptor->Name] = std::move(Kept);
        }
    }
    return Result;
}

core::Json World::SerializeResourcesKeptAcrossScenes() const {
    core::Json Result = core::Json::MakeObject();
    for (const GameResourceSlot& Slot : GameResources) {
        if (Slot.OnSceneLoad == SceneLoad::Keep) {
            Result[Slot.Descriptor->Name] = Slot.Descriptor->ToJson(Slot.Find(*this), core::FieldFilter::All);
        }
    }
    return Result;
}

std::vector<GameResourceSetter> World::CopyResourcesKeptAcrossScenes() const {
    std::vector<GameResourceSetter> Copies;
    for (const GameResourceSlot& Slot : GameResources) {
        if (Slot.OnSceneLoad == SceneLoad::Keep) {
            Copies.push_back(Slot.Copy(*this));
        }
    }
    return Copies;
}

core::Result<std::vector<GameResourceSetter>> World::ReadGameResources(
    const core::Json& Values,
    core::FieldFilter Filter
) const {
    if (!Values.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "game resources: expected an object keyed by resource name");
    }
    std::vector<GameResourceSetter> Setters;
    for (const auto& [Name, Fields] : Values.Members()) {
        const GameResourceSlot* Found = nullptr;
        for (const GameResourceSlot& Slot : GameResources) {
            if (Slot.Descriptor->Name == Name) {
                Found = &Slot;
                break;
            }
        }
        if (Found == nullptr) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("game resources: '{}' is not a game resource this game registers", Name)
            );
        }
        core::Result<GameResourceSetter> Read = Found->Read(Fields, Filter);
        if (!Read) {
            return core::Fail(std::move(Read).error().WithContext(std::format("game resource '{}'", Name)));
        }
        Setters.push_back(*std::move(Read));
    }
    return Setters;
}

}  // namespace plana::world
