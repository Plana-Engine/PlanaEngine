#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

class World;

// Where a `.prefab.json` lives: `engine://prefabs/<name>.prefab.json` or `game://prefabs/<name>.prefab.json`
// (subfolders allowed; the prefabs of gitignored local scenes in `engine://local/prefabs/`). Game C++ code never spells this: it names prefabs through the generated list
// `plana/games/<game>/Prefabs.h` (cmake/GeneratePrefabNames.cmake, built from the prefabs/ folders), so a wrong name
// fails to compile. Scene files and agents write the path string; a wrong one fails to load with a message that says
// why.
class PrefabPath {
public:
    PrefabPath() = default;
    explicit PrefabPath(std::string_view InPath)
        : Path(InPath) {}

    [[nodiscard]] const std::string& GetPath() const noexcept {
        return Path;
    }
    [[nodiscard]] bool IsSet() const noexcept {
        return !Path.empty();
    }

    bool operator==(const PrefabPath&) const = default;

private:
    std::string Path;
};

inline constexpr std::string_view PrefabFileSuffix = ".prefab.json";

// Empty when Path has the prefab path form above, otherwise what is wrong with it.
[[nodiscard]] std::string CheckPrefabPathForm(std::string_view Path);

// One entity of a prefab file. LocalUuid is the uuid written in the file; it never changes (agents and DevTools do not
// regenerate it), so instance Uuids stay the same across reloads.
struct PrefabEntity {
    core::Uuid LocalUuid{};
    // Invalid for the root.
    core::Uuid LocalParentUuid{};
    std::string Name;
    core::Json Components = core::Json::MakeObject();
};

// A checked prefab file: everything a spawn needs, so a spawn that starts never fails halfway.
struct PrefabTemplate {
    PrefabPath Path;
    std::string RequiredGameModule;
    // The root first, then every parent before its children (file order among siblings).
    std::vector<PrefabEntity> Entities;
    // Hash of the file's canonical text; replays record it to warn when a prefab changed since recording.
    u64 ContentHash = 0;
};

// Prefab files use the scene file format (SceneSerializer::CurrentSchemaVersion).
// Reads and checks a prefab document against the components registered in ComponentSource. Fails with the reason (and
// leaves OutTemplate unchanged) unless all of these hold:
//   - the scene format header and entity entries, every entity with its own uuid, no uuid twice;
//   - every component known, written by name (not engine-owned state) and every field valid;
//   - exactly one root (an entity without ChildOf); every other entity's parent is in the file, chains
//     end within World::MaxTransformParentDepth and have no cycle;
//   - root-only components (physics bodies, sockets...) only on the root;
//   - every entity link (an EntityRef such as ChildOf.parent) names an entity of the same prefab;
//   - no Prefab component inside (prefabs do not nest yet).
[[nodiscard]] core::Result<PrefabTemplate> ReadPrefabJson(
    const World& ComponentSource,
    const PrefabPath& Path,
    const core::Json& RootJson
);

// Reads Path through Vfs and checks it as ReadPrefabJson does; every message starts with the path.
[[nodiscard]] core::Result<PrefabTemplate> ReadPrefabFile(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const PrefabPath& Path
);

// Every prefab file in the content roots, engine://prefabs/... first, then game://prefabs/..., each sorted (subfolders
// included).
[[nodiscard]] std::vector<PrefabPath> ListPrefabPaths(const platform::VirtualFileSystem& Vfs);

// Uuid of a prefab entity inside one instance: the root takes InstanceRootUuid itself, every other entity
// Hash(InstanceRootUuid, LocalUuid). Nested prefabs (later) repeat the rule per level.
[[nodiscard]] core::Uuid MakePrefabInstanceUuid(
    const core::Uuid& InstanceRootUuid,
    const PrefabTemplate& Template,
    const core::Uuid& LocalUuid
);

// The entity entries (scene file form, same order as Template.Entities) of one instance whose root has
// InstanceRootUuid: uuids, ChildOf parents and every entity link inside the prefab turned into instance Uuids.
[[nodiscard]] core::Json MakePrefabInstanceEntities(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid
);

// Marks the root of a prefab instance: the prefab it was spawned from. Saving and hot reload use it; a running game
// never reads the prefab again (a prefab is a copy template).
struct PrefabComponent {
    PrefabPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Input of one Commands::SpawnPrefab: the instance's own root placement and the root component values only this
// spawn knows (a ball's velocity, its launcher). Values are copied when set, so nothing dangles until the sync point.
struct PrefabSpawnOptions {
    // With a parent, Position/Rotation/Scale are relative to it (the root's Transform is local, like any child's).
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    // The root's name; empty keeps the name written in the prefab.
    std::string Name;
    // The entity the root is attached to (its ChildOf); empty = a root of the world. It must be alive at the sync
    // point and the prefab root must hold no root-only component (physics body...), or nothing is spawned.
    EntityRef Parent{};

    // Sets one field of the root's ComponentType after the prefab's values are in (adds the component with defaults
    // when the prefab has none). Engine-owned components (OwnedComponent) do not compile here: send a request.
    template <typename ComponentType, typename FieldType>
    PrefabSpawnOptions& SetRootField(FieldType ComponentType::* Field, std::type_identity_t<FieldType> Value) {
        RootSetters.emplace_back([Field, Copied = std::move(Value)](auto& Target, EntityId Root) {
            Target.template GetOrAdd<ComponentType>(Root).*Field = Copied;
        });
        return *this;
    }
    // Replaces the root's whole ComponentType with Value.
    template <typename ComponentType>
    PrefabSpawnOptions& SetRootComponent(ComponentType Value) {
        RootSetters.emplace_back([Copied = std::move(Value)](auto& Target, EntityId Root) {
            Target.template AddOrReplace<ComponentType>(Root, Copied);
        });
        return *this;
    }

    std::vector<std::function<void(World&, EntityId)>> RootSetters;
};

// A spawn waiting in Commands for the next sync point. RootUuid was taken from the world's seeded sequence when it was
// queued, so the caller already holds the root's EntityRef.
struct PendingPrefabSpawn {
    PrefabPath Prefab;
    core::Uuid RootUuid{};
    PrefabSpawnOptions Options;
};

// Checked prefab files by path, read on first use through the virtual file system (Runtime sets it). A file that
// fails is not cached, so the next spawn reads it again after it is fixed.
class PrefabLibrary {
public:
    void SetFileSystem(const platform::VirtualFileSystem* InFiles) noexcept {
        Files = InFiles;
    }

    // The checked template at Path (never null), or an error naming the path, entity and reason.
    [[nodiscard]] core::Result<std::shared_ptr<const PrefabTemplate>> Get(
        const World& ComponentSource,
        const PrefabPath& Path
    );
    // The cached template at Path, or null when no spawn or load has read it.
    [[nodiscard]] std::shared_ptr<const PrefabTemplate> Find(const PrefabPath& Path) const {
        const auto Found = Templates.find(Path.GetPath());
        return Found != Templates.end() ? Found->second : nullptr;
    }
    // Drops cached templates (prefab files changed).
    void Clear() noexcept {
        Templates.clear();
        NewlyReadPaths.clear();
    }

    // Hot reload (PrefabHotReload.cpp): checks RootJson as the new version of Path, then brings every live instance in
    // Target up to it. Only what the file changed is written: changed fields (a field the file dropped returns to its
    // default), added or dropped components, added or dropped entities. Runtime state the file does not name and each
    // root's placement and name stay; entities gameplay removed stay removed. A file that fails the checks changes
    // nothing and the old version stays cached.
    [[nodiscard]] core::Result<void> Reload(World& Target, const PrefabPath& Path, const core::Json& RootJson);
    [[nodiscard]] bool Contains(std::string_view Path) const {
        return Templates.contains(Path);
    }
    // Every cached template as (path, content hash), sorted by path. Replays record it to warn when a prefab changed.
    [[nodiscard]] std::vector<std::pair<std::string, u64>> ListContentHashes() const {
        std::vector<std::pair<std::string, u64>> Out;
        Out.reserve(Templates.size());
        for (const auto& [Path, Template] : Templates) {
            Out.emplace_back(Path, Template->ContentHash);
        }
        return Out;
    }
    // Paths read since the last call, for the file watcher.
    [[nodiscard]] std::vector<std::string> TakeNewlyReadPaths() {
        return std::exchange(NewlyReadPaths, {});
    }

private:
    std::map<std::string, std::shared_ptr<const PrefabTemplate>, std::less<>> Templates;
    std::vector<std::string> NewlyReadPaths;
    const platform::VirtualFileSystem* Files = nullptr;
};

// Spawns one prefab instance now, all or nothing: the template is read and checked, every instance Uuid must be free
// (the same prefab spawned twice with one root Uuid is refused), and only then are the entities created. On failure
// no entity is left and the error says why. World::ApplyCommands calls this for Commands::SpawnPrefab.
[[nodiscard]] core::Result<void> SpawnPrefabNow(World& Target, const PendingPrefabSpawn& Spawn);

// A scene file holds only the root of each prefab instance: its uuid, name, placement and parent (Transform, ChildOf),
// Prefab, and its links to the rest of the scene (SceneReferences: reference fields, see IsReferenceField). Loading
// calls this on that root to bring in the rest: the prefab's root components (the root's placement and parent stay),
// then SceneReferences over them, and every other entity, with the same uuids a spawn gives. A failure leaves no new
// entity and says why.
[[nodiscard]] core::Result<void> ExpandPrefabInstance(World& Target, EntityId Root, const core::Json& SceneReferences);
// Components a scene entry of an instance root holds whole: its placement, parent and prefab.
inline constexpr std::array<std::string_view, 3> PrefabInstanceRootComponents = {"Transform", "ChildOf", "Prefab"};
// True for a field that names another entity (an EntityRef, reflected as FieldKind::Uuid). Of an instance root's other
// components a scene sets only these: what the instance links to in this scene, which its prefab cannot know. Every
// other value comes from the prefab (no instance overrides).
[[nodiscard]] bool IsReferenceField(const World& Source, std::string_view Component, std::string_view JsonKey);
// Moves out of an instance root's scene components everything but PrefabInstanceRootComponents: its scene references.
[[nodiscard]] core::Json TakeSceneReferences(core::Json& Components);
// Uuids of an instance's entities other than its root (empty when its prefab was never read).
[[nodiscard]] std::vector<core::Uuid> ListPrefabInstanceMembers(const World& Source, EntityId Root);
}  // namespace plana::world

namespace plana::core {

// Reflected as the path string; a value that is not a prefab path is refused with the reason.
template <>
struct FieldCodec<world::PrefabPath> {
    static constexpr FieldKind Kind = FieldKind::String;

    [[nodiscard]] static core::Json ToJson(const world::PrefabPath& Value) {
        return Value.GetPath();
    }

    [[nodiscard]] static Result<world::PrefabPath> FromJson(const core::Json& Json);
};

}  // namespace plana::core
