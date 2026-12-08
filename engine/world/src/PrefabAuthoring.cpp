// "Save as prefab": turns a live entity subtree into the content of a new .prefab.json.

#include "plana/world/PrefabAuthoring.h"

#include <format>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "plana/core/JsonRead.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

// Replaces every string in Value that names an entity: one in Renamed becomes its new uuid; another live entity is a
// link out of the selection and is reported in OutOutside.
void RemapEntityLinks(
    nlohmann::json& Value,
    const World& Source,
    const std::map<std::string, std::string, std::less<>>& Renamed,
    std::string& OutOutside
) {
    if (Value.is_object() || Value.is_array()) {
        for (nlohmann::json& Child : Value) {
            RemapEntityLinks(Child, Source, Renamed, OutOutside);
        }
        return;
    }
    const std::string* const Text = core::JsonAsString(Value);
    core::Uuid Id{};
    if (Text == nullptr || !core::Uuid::TryParse(*Text, Id) || !Id.IsValid()) {
        return;
    }
    if (const auto Found = Renamed.find(*Text); Found != Renamed.end()) {
        Value = Found->second;
    } else if (OutOutside.empty() && Source.FindEntityByUuid(Id).IsValid()) {
        OutOutside = *Text;
    }
}

// Uuids of every entity that belongs to a prefab instance: the roots and their members.
std::set<core::Uuid> CollectInstanceEntities(const World& Source) {
    std::set<core::Uuid> Out;
    Source.EachDeterministic<PrefabComponent>([&](EntityId Root, const PrefabComponent& /*Prefab*/) {
        Out.insert(Source.GetUuid(Root));
        for (const core::Uuid& Member : ListPrefabInstanceMembers(Source, Root)) {
            Out.insert(Member);
        }
    });
    return Out;
}

}  // namespace

bool BuildPrefabFromEntities(const World& Source, EntityId Root, nlohmann::json& OutPrefab, std::string& OutError) {
    if (!Source.IsAlive(Root)) {
        OutError = "the entity to save as a prefab does not exist";
        return false;
    }
    const std::vector<EntityId> Entities = Source.CollectWithDescendants(Root);
    const std::set<core::Uuid> InInstances = CollectInstanceEntities(Source);
    std::map<std::string, std::string, std::less<>> Renamed;
    for (const EntityId Entity : Entities) {
        const core::Uuid Id = Source.GetUuid(Entity);
        if (InInstances.contains(Id)) {
            OutError = std::format(
                "entity {} belongs to a prefab instance; prefabs cannot hold other prefabs yet",
                Id.ToString()
            );
            return false;
        }
        Renamed.emplace(Id.ToString(), core::Uuid::NewRandom().ToString());
    }

    nlohmann::json Entries = nlohmann::json::array();
    for (const EntityId Entity : Entities) {
        const nlohmann::json Full = Source.SerializeEntity(Entity);
        const nlohmann::json* const Components = core::JsonFind(Full, "components");
        nlohmann::json Kept = Components != nullptr ? SceneSerializer::SceneComponentsOf(Source, Entity, *Components)
                                                    : nlohmann::json::object();
        if (Entity == Root) {
            // The instance brings its own placement and parent.
            Kept.erase("ChildOf");
            if (Kept.contains("Transform")) {
                Kept["Transform"] = nlohmann::json::object();
            }
        }
        std::string Outside;
        RemapEntityLinks(Kept, Source, Renamed, Outside);
        if (!Outside.empty()) {
            OutError = std::format(
                "entity {} refers to entity {} outside the selection; a prefab can only link inside itself",
                Source.GetUuid(Entity).ToString(),
                Outside
            );
            return false;
        }
        Entries.push_back(
            nlohmann::json{
                {"uuid", Renamed.at(Source.GetUuid(Entity).ToString())},
                {"name", core::JsonStringOr(Full, "name")},
                {"tag", core::JsonStringOr(Full, "tag")},
                {"components", std::move(Kept)},
            }
        );
    }

    OutPrefab = nlohmann::json{
        {"schema_version", SceneSerializer::CurrentSchemaVersion},
        {"entities", std::move(Entries)},
    };
    if (!Source.GetRequiredGameModule().empty()) {
        OutPrefab["required_game_module"] = Source.GetRequiredGameModule();
    }
    return true;
}

}  // namespace plana::world
