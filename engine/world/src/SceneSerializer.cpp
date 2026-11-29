#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

bool ValidateSceneHeader(const nlohmann::json& RootJson, std::string& OutSceneName,
                         std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "scene root must be a JSON object";
        return false;
    }

    const int Version = RootJson.value("schema_version", SceneSerializer::CurrentSchemaVersion);
    if (Version != SceneSerializer::CurrentSchemaVersion) {
        OutError = std::format("unsupported scene schema_version {} (expected {})", Version,
                               SceneSerializer::CurrentSchemaVersion);
        return false;
    }

    if (RootJson.contains("scene_name") && !RootJson["scene_name"].is_string()) {
        OutError = "'scene_name' must be a string";
        return false;
    }
    OutSceneName = RootJson.value("scene_name", std::string("untitled"));

    if (!RootJson.contains("entities") || !RootJson["entities"].is_array()) {
        OutError = "scene must contain an 'entities' array";
        return false;
    }
    return true;
}

bool ParseEntityEntry(const nlohmann::json& EntryJson, core::Uuid& OutUuid, std::string& OutName,
                      std::string& OutTag, const nlohmann::json*& OutComponents,
                      std::string& OutError) {
    if (!EntryJson.is_object()) {
        OutError = "entity entry must be a JSON object";
        return false;
    }

    OutUuid = core::Uuid{};
    if (EntryJson.contains("uuid")) {
        if (!EntryJson["uuid"].is_string() ||
            !core::Uuid::TryParse(EntryJson["uuid"].get_ref<const std::string&>(), OutUuid)) {
            OutError = "entity 'uuid' is invalid";
            return false;
        }
    }

    OutName = EntryJson.value("name", std::string{});
    OutTag = EntryJson.value("tag", std::string{});

    static const nlohmann::json EmptyObj = nlohmann::json::object();
    if (EntryJson.contains("components")) {
        if (!EntryJson["components"].is_object()) {
            OutError = "entity 'components' must be a JSON object";
            return false;
        }
        OutComponents = &EntryJson["components"];
    } else {
        OutComponents = &EmptyObj;
    }
    return true;
}

}  // namespace

nlohmann::json SceneSerializer::SaveToJson(const World& SourceWorld) {
    struct SortedEntityRecord {
        std::string UuidText;
        EntityId Id{};
    };

    const std::vector<EntityId> Alive = SourceWorld.GetAliveEntitiesSorted();
    std::vector<SortedEntityRecord> Sorted;
    Sorted.reserve(Alive.size());
    for (const EntityId Entity : Alive) {
        Sorted.push_back(SortedEntityRecord{
            .UuidText = SourceWorld.GetUuid(Entity).ToString(),
            .Id = Entity,
        });
    }

    std::ranges::sort(Sorted, [](const SortedEntityRecord& Lhs, const SortedEntityRecord& Rhs) {
        return Lhs.UuidText < Rhs.UuidText;
    });

    nlohmann::json EntitiesArray = nlohmann::json::array();
    for (const SortedEntityRecord& Rec : Sorted) {
        nlohmann::json Full = SourceWorld.SerializeEntity(Rec.Id);
        nlohmann::json CleanEntry{
            {"uuid", Rec.UuidText},
            {"name", Full.value("name", std::string{})},
            {"tag", Full.value("tag", std::string{})},
            {"components", Full["components"]},
        };
        EntitiesArray.push_back(std::move(CleanEntry));
    }

    return nlohmann::json{
        {"schema_version", CurrentSchemaVersion},
        {"scene_name", SourceWorld.GetSceneName()},
        {"entities", std::move(EntitiesArray)},
    };
}

bool SceneSerializer::LoadFromJson(World& TargetWorld, const nlohmann::json& RootJson,
                                   std::string& OutError) {
    std::string NewSceneName;
    if (!ValidateSceneHeader(RootJson, NewSceneName, OutError)) {
        return false;
    }

    // Validate into a staging world first so syntax/type errors leave TargetWorld intact.
    World Staging(TargetWorld.GetDeterministicSeed());
    Staging.SetSceneName(NewSceneName);

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Comps = nullptr;
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Comps, OutError)) {
            return false;
        }

        const EntityId Created = Staging.CreateEntity(Name, Id);
        if (!Name.empty() || !Tag.empty()) {
            auto& NameComp = Staging.AddOrReplace<NameComponent>(Created);
            NameComp.Name = Name;
            NameComp.Tag = Tag;
        }
        if (!Staging.ApplyEntityComponentsJson(Created, *Comps, OutError)) {
            return false;
        }
    }

    // Commit validated scene into TargetWorld.
    TargetWorld.Clear();
    TargetWorld.SetSceneName(NewSceneName);
    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Comps = nullptr;
        (void)ParseEntityEntry(Entry, Id, Name, Tag, Comps, OutError);

        const EntityId Created = TargetWorld.CreateEntity(Name, Id);
        if (!Name.empty() || !Tag.empty()) {
            auto& NameComp = TargetWorld.AddOrReplace<NameComponent>(Created);
            NameComp.Name = Name;
            NameComp.Tag = Tag;
        }
        (void)TargetWorld.ApplyEntityComponentsJson(Created, *Comps, OutError);
    }
    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::HotReloadFromJson(World& TargetWorld, const nlohmann::json& RootJson,
                                        std::string& OutError, const nlohmann::json* PreviousJson) {
    std::string NewSceneName;
    if (!ValidateSceneHeader(RootJson, NewSceneName, OutError)) {
        return false;
    }

    // Pre-validate every entry before mutating the live World.
    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    if (!LoadFromJson(ValidationWorld, RootJson, OutError)) {
        return false;
    }

    std::unordered_map<std::string, const nlohmann::json*> PrevEntitiesByUuid;
    if (PreviousJson != nullptr && PreviousJson->is_object() &&
        PreviousJson->contains("entities") && (*PreviousJson)["entities"].is_array()) {
        for (const nlohmann::json& PrevEnt : (*PreviousJson)["entities"]) {
            if (PrevEnt.is_object() && PrevEnt.contains("uuid") && PrevEnt["uuid"].is_string()) {
                PrevEntitiesByUuid[PrevEnt["uuid"].get<std::string>()] = &PrevEnt;
            }
        }
    }

    TargetWorld.SetSceneName(NewSceneName);
    std::unordered_set<core::Uuid, core::UuidHasher> SeenUuids;
    const auto Registered = TargetWorld.GetRegisteredComponents();

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Comps = nullptr;
        (void)ParseEntityEntry(Entry, Id, Name, Tag, Comps, OutError);

        const nlohmann::json* PrevEntry = nullptr;
        if (Id.IsValid()) {
            const auto FoundPrev = PrevEntitiesByUuid.find(Id.ToString());
            if (FoundPrev != PrevEntitiesByUuid.end()) {
                PrevEntry = FoundPrev->second;
            }
        }

        EntityId Entity = Id.IsValid() ? TargetWorld.FindEntityByUuid(Id) : EntityId{};
        const bool NewlySpawned = !Entity.IsValid();
        if (NewlySpawned) {
            Entity = TargetWorld.CreateEntity(Name, Id);
            Id = TargetWorld.GetUuid(Entity);
        }
        SeenUuids.insert(Id);

        const bool NameOrTagChanged = NewlySpawned || PrevEntry == nullptr ||
                                      PrevEntry->value("name", std::string{}) != Name ||
                                      PrevEntry->value("tag", std::string{}) != Tag;

        if (NameOrTagChanged) {
            if (!Name.empty() || !Tag.empty()) {
                auto& NameComp = TargetWorld.AddOrReplace<NameComponent>(Entity);
                NameComp.Name = Name;
                NameComp.Tag = Tag;
            } else {
                (void)TargetWorld.Remove<NameComponent>(Entity);
            }
        }

        if (NewlySpawned || PrevEntry == nullptr || !PrevEntry->contains("components") ||
            !(*PrevEntry)["components"].is_object()) {
            if (!TargetWorld.ApplyEntityComponentsJson(Entity, *Comps, OutError)) {
                return false;
            }
        } else {
            // Delta-only patch: only overwrite component fields that actually changed on disk so
            // live FreeCamera / KinematicMotion runtime state is preserved!
            const nlohmann::json& PrevComps = (*PrevEntry)["components"];
            nlohmann::json DeltaComps = nlohmann::json::object();
            for (const auto& [CompName, CompVal] : Comps->items()) {
                if (!PrevComps.contains(CompName) || !PrevComps[CompName].is_object() ||
                    !CompVal.is_object()) {
                    DeltaComps[CompName] = CompVal;
                    continue;
                }
                const nlohmann::json& OldCompVal = PrevComps[CompName];
                nlohmann::json ChangedFields = nlohmann::json::object();
                for (const auto& [FieldKey, FieldVal] : CompVal.items()) {
                    if (!OldCompVal.contains(FieldKey) || OldCompVal[FieldKey] != FieldVal) {
                        ChangedFields[FieldKey] = FieldVal;
                    }
                }
                if (!ChangedFields.empty()) {
                    DeltaComps[CompName] = std::move(ChangedFields);
                }
            }
            if (!DeltaComps.empty() &&
                !TargetWorld.ApplyEntityComponentsJson(Entity, DeltaComps, OutError)) {
                return false;
            }
        }

        // Remove serialized components that were deleted from this entity's JSON definition.
        for (const core::TypeDescriptor* Desc : Registered) {
            if (Desc->Name == "Name") {
                continue;
            }
            if (!Comps->contains(Desc->Name)) {
                IComponentPool* Pool = TargetWorld.FindPoolByName(Desc->Name);
                if (Pool != nullptr) {
                    (void)Pool->Remove(Entity);
                }
            }
        }
    }

    // Destroy entities that were removed from the scene file (while preserving dynamically
    // spawned runtime/IPC entities that were never part of PreviousJson).
    const std::vector<EntityId> ExistingAlive = TargetWorld.GetAliveEntitiesSorted();
    for (const EntityId Entity : ExistingAlive) {
        const core::Uuid ExistingUuid = TargetWorld.GetUuid(Entity);
        if (SeenUuids.contains(ExistingUuid)) {
            continue;
        }
        const bool WasFromSceneFile =
            (PreviousJson == nullptr) || PrevEntitiesByUuid.contains(ExistingUuid.ToString());
        if (WasFromSceneFile) {
            (void)TargetWorld.DestroyEntity(Entity);
        }
    }

    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::SaveSceneFile(const World& SourceWorld, platform::VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    const nlohmann::json Json = SaveToJson(SourceWorld);
    const std::string Formatted = Json.dump(2) + "\n";
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Formatted)) {
        OutError = std::format("failed to write scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

bool SceneSerializer::LoadSceneFile(World& TargetWorld, const platform::VirtualFileSystem& Vfs,
                                    std::string_view LogicalOrPhysicalPath, std::string& OutError) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("scene file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }

    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(TargetWorld, Parsed, OutError);
}

bool SceneSerializer::HotReloadSceneFile(World& TargetWorld, const platform::VirtualFileSystem& Vfs,
                                         std::string_view LogicalOrPhysicalPath,
                                         std::string& OutError) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("scene file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }

    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("invalid JSON syntax in scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return HotReloadFromJson(TargetWorld, Parsed, OutError);
}

}  // namespace plana::world
