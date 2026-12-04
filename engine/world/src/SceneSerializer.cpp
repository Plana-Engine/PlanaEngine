#include "plana/world/SceneSerializer.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

struct SceneHeader {
    std::string SceneName;
    std::string RequiredGameModule;
};

bool ValidateSceneHeader(const nlohmann::json& RootJson, SceneHeader& OutHeader, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "scene root must be a JSON object";
        return false;
    }

    int Version = SceneSerializer::CurrentSchemaVersion;
    if (RootJson.contains("schema_version")) {
        if (!RootJson["schema_version"].is_number_integer()) {
            OutError = "'schema_version' must be an integer";
            return false;
        }
        Version = RootJson["schema_version"].get<int>();
    }
    if (Version < SceneSerializer::MinCameraFreeSchemaVersion || Version > SceneSerializer::CurrentSchemaVersion) {
        OutError = std::format(
            "unsupported scene schema_version {} (expected {})",
            Version,
            SceneSerializer::CurrentSchemaVersion
        );
        return false;
    }

    if (RootJson.contains("scene_name") && !RootJson["scene_name"].is_string()) {
        OutError = "'scene_name' must be a string";
        return false;
    }
    OutHeader.SceneName =
        RootJson.contains("scene_name") ? RootJson["scene_name"].get<std::string>() : std::string("untitled");

    if (RootJson.contains("required_game_module") && !RootJson["required_game_module"].is_string()) {
        OutError = "'required_game_module' must be a string";
        return false;
    }
    OutHeader.RequiredGameModule = RootJson.value("required_game_module", std::string{});

    if (!RootJson.contains("entities") || !RootJson["entities"].is_array()) {
        OutError = "scene must contain an 'entities' array";
        return false;
    }

    // Schema v1 stored camera rotations with a -Z forward; v2 cameras face +Z like every entity. Loading a v1
    // camera as-is would silently look backwards, so reject it.
    if (Version < 2) {
        for (const nlohmann::json& EntryJson : RootJson["entities"]) {
            if (EntryJson.is_object() && EntryJson.contains("components") && EntryJson["components"].is_object() &&
                EntryJson["components"].contains("Camera")) {
                OutError = std::format(
                    "scene schema_version {} stores cameras facing -Z; this old format is no longer supported, "
                    "recreate the scene at schema_version {} (cameras face +Z)",
                    Version,
                    SceneSerializer::CurrentSchemaVersion
                );
                return false;
            }
        }
    }
    // Schema v3 stores physical light units; v2 light values were unitless multipliers and would load as
    // near-black lux / lumens, so reject them.
    if (Version < 3) {
        for (const nlohmann::json& EntryJson : RootJson["entities"]) {
            if (!EntryJson.is_object() || !EntryJson.contains("components") || !EntryJson["components"].is_object()) {
                continue;
            }
            const nlohmann::json& Components = EntryJson["components"];
            for (const char* LightComponent : {"DirectionalLight", "PointLight", "SpotLight", "Environment"}) {
                if (Components.contains(LightComponent)) {
                    OutError = std::format(
                        "scene schema_version {} stores unitless light values ({}); this old format is no longer "
                        "supported, recreate the scene at schema_version {} (lux / lumens / nits with a camera EV100)",
                        Version,
                        LightComponent,
                        SceneSerializer::CurrentSchemaVersion
                    );
                    return false;
                }
            }
        }
    }
    return true;
}

bool ParseEntityEntry(
    const nlohmann::json& EntryJson,
    core::Uuid& OutUuid,
    std::string& OutName,
    std::string& OutTag,
    const nlohmann::json*& OutComponents,
    std::string& OutError
) {
    if (!EntryJson.is_object()) {
        OutError = "entity entry must be a JSON object";
        return false;
    }

    OutUuid = core::Uuid{};
    if (EntryJson.contains("uuid")) {
        if (!EntryJson["uuid"].is_string() ||
            !core::Uuid::TryParse(EntryJson["uuid"].get_ref<const std::string&>(), OutUuid) || !OutUuid.IsValid()) {
            OutError = "entity 'uuid' is invalid";
            return false;
        }
    }

    if (EntryJson.contains("name") && !EntryJson["name"].is_string()) {
        OutError = "entity 'name' must be a string";
        return false;
    }
    if (EntryJson.contains("tag") && !EntryJson["tag"].is_string()) {
        OutError = "entity 'tag' must be a string";
        return false;
    }
    OutName = EntryJson.contains("name") ? EntryJson["name"].get<std::string>() : std::string{};
    OutTag = EntryJson.contains("tag") ? EntryJson["tag"].get<std::string>() : std::string{};

    static const nlohmann::json EmptyObject = nlohmann::json::object();
    if (EntryJson.contains("components")) {
        if (!EntryJson["components"].is_object()) {
            OutError = "entity 'components' must be a JSON object";
            return false;
        }
        OutComponents = &EntryJson["components"];
    } else {
        OutComponents = &EmptyObject;
    }
    return true;
}

[[nodiscard]] nlohmann::json MakeSceneEntry(const World& SourceWorld, EntityId Entity, const std::string& UuidText) {
    nlohmann::json Full = SourceWorld.SerializeEntity(Entity);
    return nlohmann::json{
        {"uuid", UuidText},
        {"name", Full.value("name", std::string{})},
        {"tag", Full.value("tag", std::string{})},
        {"components", Full["components"]},
    };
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
        Sorted.push_back(
            SortedEntityRecord{
                .UuidText = SourceWorld.GetUuid(Entity).ToString(),
                .Id = Entity,
            }
        );
    }

    std::ranges::sort(Sorted, [](const SortedEntityRecord& Lhs, const SortedEntityRecord& Rhs) {
        return Lhs.UuidText < Rhs.UuidText;
    });

    nlohmann::json EntitiesArray = nlohmann::json::array();
    for (const SortedEntityRecord& Record : Sorted) {
        EntitiesArray.push_back(MakeSceneEntry(SourceWorld, Record.Id, Record.UuidText));
    }

    nlohmann::json Root{
        {"schema_version", CurrentSchemaVersion},
        {"scene_name", SourceWorld.GetSceneName()},
    };
    if (!SourceWorld.GetRequiredGameModule().empty()) {
        Root["required_game_module"] = SourceWorld.GetRequiredGameModule();
    }
    Root["entities"] = std::move(EntitiesArray);
    return Root;
}

bool SceneSerializer::LoadFromJson(World& TargetWorld, const nlohmann::json& RootJson, std::string& OutError) {
    SceneHeader Header;
    if (!ValidateSceneHeader(RootJson, Header, OutError)) {
        return false;
    }

    // Validate into a staging world first (including any custom registered game components) so
    // syntax/type/duplicate-UUID errors leave TargetWorld intact.
    World Staging(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(Staging);
    Staging.SetSceneName(Header.SceneName);
    Staging.SetRequiredGameModule(Header.RequiredGameModule);
    std::unordered_set<core::Uuid, core::UuidHasher> ExplicitUuids;

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        if (!ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError)) {
            return false;
        }
        if (Id.IsValid() && !ExplicitUuids.insert(Id).second) {
            OutError = std::format("duplicate entity uuid '{}' in scene", Id.ToString());
            return false;
        }

        const EntityId Created = Staging.CreateEntity(Name, Id);
        if (!Name.empty() || !Tag.empty()) {
            auto& EntityName = Staging.AddOrReplace<NameComponent>(Created);
            EntityName.Name = Name;
            EntityName.Tag = Tag;
        }
        if (!Staging.ApplyEntityComponentsJson(Created, *Components, OutError, core::FieldFlags::Serializable)) {
            return false;
        }
    }

    // Commit validated scene into TargetWorld.
    TargetWorld.Clear();
    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        (void)ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError);

        const EntityId Created = TargetWorld.CreateEntity(Name, Id);
        if (!Name.empty() || !Tag.empty()) {
            auto& EntityName = TargetWorld.AddOrReplace<NameComponent>(Created);
            EntityName.Name = Name;
            EntityName.Tag = Tag;
        }
        (void)TargetWorld.ApplyEntityComponentsJson(Created, *Components, OutError, core::FieldFlags::Serializable);
    }
    // A parent_uuid nobody has is silently ignored by SyncTransforms (the child keeps its stored position), so say so.
    TargetWorld.EachDeterministic<TransformComponent>(
        [&TargetWorld](EntityId Entity, const TransformComponent& Transform) {
            if (Transform.ParentUuid.IsValid() && !TargetWorld.FindEntityByUuid(Transform.ParentUuid).IsValid()) {
                PLANA_LOG_WARN(
                    "Scene",
                    "Entity {} has parent_uuid {} but no entity has that Uuid; it is not parented",
                    TargetWorld.GetUuid(Entity).ToString(),
                    Transform.ParentUuid.ToString()
                );
            }
        }
    );
    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::HotReloadFromJson(
    World& TargetWorld,
    const nlohmann::json& RootJson,
    std::string& OutError,
    const nlohmann::json* PreviousJson
) {
    SceneHeader Header;
    if (!ValidateSceneHeader(RootJson, Header, OutError)) {
        return false;
    }

    // Pre-validate every entry (including custom registered components) before mutating
    // TargetWorld.
    World ValidationWorld(TargetWorld.GetDeterministicSeed());
    TargetWorld.CloneRegisteredComponentsTo(ValidationWorld);
    if (!LoadFromJson(ValidationWorld, RootJson, OutError)) {
        return false;
    }

    std::unordered_map<core::Uuid, const nlohmann::json*, core::UuidHasher> PreviousEntitiesByUuid;
    if (PreviousJson != nullptr && PreviousJson->is_object() && PreviousJson->contains("entities") &&
        (*PreviousJson)["entities"].is_array()) {
        for (const nlohmann::json& PreviousEntity : (*PreviousJson)["entities"]) {
            if (PreviousEntity.is_object() && PreviousEntity.contains("uuid") && PreviousEntity["uuid"].is_string()) {
                core::Uuid PreviousUuid{};
                if (core::Uuid::TryParse(PreviousEntity["uuid"].get_ref<const std::string&>(), PreviousUuid) &&
                    PreviousUuid.IsValid()) {
                    PreviousEntitiesByUuid[PreviousUuid] = &PreviousEntity;
                }
            }
        }
    }

    TargetWorld.SetSceneName(Header.SceneName);
    TargetWorld.SetRequiredGameModule(Header.RequiredGameModule);
    std::unordered_set<core::Uuid, core::UuidHasher> SeenUuids;
    const auto Registered = TargetWorld.GetRegisteredComponents();

    for (const nlohmann::json& Entry : RootJson["entities"]) {
        core::Uuid Id{};
        std::string Name;
        std::string Tag;
        const nlohmann::json* Components = nullptr;
        (void)ParseEntityEntry(Entry, Id, Name, Tag, Components, OutError);

        const nlohmann::json* PreviousEntry = nullptr;
        if (Id.IsValid()) {
            const auto FoundPrevious = PreviousEntitiesByUuid.find(Id);
            if (FoundPrevious != PreviousEntitiesByUuid.end()) {
                PreviousEntry = FoundPrevious->second;
            }
        }

        EntityId Entity = Id.IsValid() ? TargetWorld.FindEntityByUuid(Id) : EntityId{};
        const bool NewlySpawned = !Entity.IsValid();
        if (NewlySpawned) {
            Entity = TargetWorld.CreateEntity(Name, Id);
            Id = TargetWorld.GetUuid(Entity);
        }
        SeenUuids.insert(Id);

        const std::string PreviousName =
            (PreviousEntry != nullptr && PreviousEntry->contains("name") && (*PreviousEntry)["name"].is_string())
            ? (*PreviousEntry)["name"].get<std::string>()
            : std::string{};
        const std::string PreviousTag =
            (PreviousEntry != nullptr && PreviousEntry->contains("tag") && (*PreviousEntry)["tag"].is_string())
            ? (*PreviousEntry)["tag"].get<std::string>()
            : std::string{};
        const bool NameOrTagChanged =
            NewlySpawned || PreviousEntry == nullptr || PreviousName != Name || PreviousTag != Tag;

        if (NameOrTagChanged) {
            if (!Name.empty() || !Tag.empty()) {
                auto& EntityName = TargetWorld.AddOrReplace<NameComponent>(Entity);
                EntityName.Name = Name;
                EntityName.Tag = Tag;
            } else {
                (void)TargetWorld.Remove<NameComponent>(Entity);
            }
        }

        if (NewlySpawned || PreviousEntry == nullptr || !PreviousEntry->contains("components") ||
            !(*PreviousEntry)["components"].is_object()) {
            if (!TargetWorld.ApplyEntityComponentsJson(Entity, *Components, OutError, core::FieldFlags::Serializable)) {
                return false;
            }
        } else {
            // Delta-only patch: overwrite component fields that changed on disk AND revert fields
            // explicitly deleted from disk back to component defaults, while preserving untouched
            // live runtime state (such as FreeCamera / KinematicMotion).
            const nlohmann::json& PreviousComponents = (*PreviousEntry)["components"];
            nlohmann::json DeltaComponents = nlohmann::json::object();
            for (const auto& [ComponentName, ComponentValue] : Components->items()) {
                if (!PreviousComponents.contains(ComponentName) || !PreviousComponents[ComponentName].is_object() ||
                    !ComponentValue.is_object()) {
                    DeltaComponents[ComponentName] = ComponentValue;
                    continue;
                }
                const nlohmann::json& OldComponentValue = PreviousComponents[ComponentName];
                nlohmann::json ChangedFields = nlohmann::json::object();
                for (const auto& [FieldKey, FieldValue] : ComponentValue.items()) {
                    if (!OldComponentValue.contains(FieldKey) || OldComponentValue[FieldKey] != FieldValue) {
                        ChangedFields[FieldKey] = FieldValue;
                    }
                }
                if (const IComponentPool* Pool = TargetWorld.FindPoolByName(ComponentName); Pool != nullptr) {
                    nlohmann::json DefaultJson;
                    for (const auto& [OldKey, OldValue] : OldComponentValue.items()) {
                        (void)OldValue;
                        if (!ComponentValue.contains(OldKey)) {
                            if (DefaultJson.is_null()) {
                                DefaultJson = Pool->SerializeDefaultJson();
                            }
                            if (DefaultJson.is_object() && DefaultJson.contains(OldKey)) {
                                ChangedFields[OldKey] = DefaultJson[OldKey];
                            }
                        }
                    }
                }
                if (!ChangedFields.empty()) {
                    DeltaComponents[ComponentName] = std::move(ChangedFields);
                }
            }
            if (!DeltaComponents.empty() &&
                !TargetWorld
                     .ApplyEntityComponentsJson(Entity, DeltaComponents, OutError, core::FieldFlags::Serializable)) {
                return false;
            }
        }

        // Remove serialized components that were deleted from this entity's JSON definition.
        for (const core::TypeDescriptor* Description : Registered) {
            if (Description->Name == "Name" || Description->RuntimeOnly) {
                continue;
            }
            if (!Components->contains(Description->Name)) {
                IComponentPool* Pool = TargetWorld.FindPoolByName(Description->Name);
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
        const bool WasFromSceneFile = (PreviousJson == nullptr) || PreviousEntitiesByUuid.contains(ExistingUuid);
        if (WasFromSceneFile) {
            (void)TargetWorld.DestroyEntity(Entity);
        }
    }

    TargetWorld.SyncTransforms();
    return true;
}

bool SceneSerializer::SaveSceneFile(
    const World& SourceWorld,
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    const nlohmann::json Json = SaveToJson(SourceWorld);
    const std::string Formatted = core::ToCanonicalJsonText(Json);
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Formatted)) {
        OutError = std::format("failed to write scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

bool SceneSerializer::PatchSceneFile(
    const World& SourceWorld,
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::span<const SceneFieldEdit> Edits,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("scene file not found: '{}'", LogicalOrPhysicalPath);
        return false;
    }
    nlohmann::json Root = nlohmann::json::parse(RawText, nullptr, false);
    if (Root.is_discarded() || !Root.is_object() || !Root.contains("entities") || !Root["entities"].is_array()) {
        OutError = std::format("'{}' is not a valid scene file", LogicalOrPhysicalPath);
        return false;
    }

    nlohmann::json& Entities = Root["entities"];
    std::unordered_map<core::Uuid, usize, core::UuidHasher> EntryIndexByUuid;
    for (usize Index = 0; Index < Entities.size(); ++Index) {
        const nlohmann::json& Entry = Entities[Index];
        core::Uuid Id{};
        if (Entry.is_object() && Entry.contains("uuid") && Entry["uuid"].is_string() &&
            core::Uuid::TryParse(Entry["uuid"].get_ref<const std::string&>(), Id) && Id.IsValid()) {
            EntryIndexByUuid.emplace(Id, Index);
        }
    }

    for (const SceneFieldEdit& Edit : Edits) {
        const EntityId Entity = SourceWorld.FindEntityByUuid(Edit.EntityUuid);
        if (!Entity.IsValid() || !SourceWorld.IsAlive(Entity)) {
            continue;
        }
        const auto FoundEntry = EntryIndexByUuid.find(Edit.EntityUuid);
        if (FoundEntry == EntryIndexByUuid.end()) {
            EntryIndexByUuid.emplace(Edit.EntityUuid, Entities.size());
            Entities.push_back(MakeSceneEntry(SourceWorld, Entity, Edit.EntityUuid.ToString()));
            continue;
        }

        nlohmann::json& Entry = Entities[FoundEntry->second];
        if (Edit.Component == "Name") {
            // Name/Tag live in the entry header, not under "components".
            const nlohmann::json Live = MakeSceneEntry(SourceWorld, Entity, Edit.EntityUuid.ToString());
            Entry["name"] = Live["name"];
            Entry["tag"] = Live["tag"];
            continue;
        }
        const IComponentPool* Pool = SourceWorld.FindPoolByName(Edit.Component);
        nlohmann::json LiveComponent;
        if (Pool == nullptr || !Pool->SerializeEntityJson(Entity, LiveComponent) || !LiveComponent.is_object()) {
            continue;
        }
        if (!Entry.contains("components") || !Entry["components"].is_object()) {
            Entry["components"] = nlohmann::json::object();
        }
        nlohmann::json& StoredComponents = Entry["components"];
        if (!StoredComponents.contains(Edit.Component) || !StoredComponents[Edit.Component].is_object()) {
            StoredComponents[Edit.Component] = std::move(LiveComponent);
        } else if (LiveComponent.contains(Edit.Field)) {
            StoredComponents[Edit.Component][Edit.Field] = LiveComponent[Edit.Field];
        }
    }

    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, core::ToCanonicalJsonText(Root))) {
        OutError = std::format("failed to write scene file '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

bool SceneSerializer::LoadSceneFile(
    World& TargetWorld,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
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

bool SceneSerializer::HotReloadSceneFile(
    World& TargetWorld,
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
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
