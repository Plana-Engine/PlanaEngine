#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/AssetPath.h"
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

struct PrefabEntity {
    core::Uuid LocalUuid{};
    core::Uuid LocalParentUuid{};
    std::string Name;
    core::Json Components = core::Json::MakeObject();
};

struct PrefabTemplate {
    core::PrefabPath Path;
    std::string RequiredGameModule;
    std::vector<PrefabEntity> Entities;
    // The prefabs a variant is made from, the nearest first; empty for a prefab of its own.
    std::vector<core::PrefabPath> Bases;
    // Levels of descendants below the root.
    u32 Height = 0;
    u64 ContentHash = 0;
};

[[nodiscard]] core::Result<PrefabTemplate> ReadPrefabJson(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Files,
    const core::PrefabPath& Path,
    const core::Json& FileJson
);

[[nodiscard]] core::Result<PrefabTemplate> ReadPrefabFile(
    const World& ComponentSource,
    const platform::VirtualFileSystem& Vfs,
    const core::PrefabPath& Path
);

[[nodiscard]] std::vector<core::PrefabPath> ListPrefabPaths(const platform::VirtualFileSystem& Vfs);

[[nodiscard]] core::Uuid MakePrefabInstanceUuid(
    const core::Uuid& InstanceRootUuid,
    const PrefabTemplate& Template,
    const core::Uuid& LocalUuid
);

struct PrefabInstanceEntity {
    core::Uuid Id{};
    std::string Name;
    core::Json Components;

    bool operator==(const PrefabInstanceEntity&) const = default;
};

// The components that Entity of the template has in the instance under InstanceRootUuid.
[[nodiscard]] core::Json MakePrefabInstanceComponents(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const PrefabEntity& Entity,
    const core::Uuid& InstanceRootUuid
);

// One for each entity of the template, in the same order: the root first.
[[nodiscard]] std::vector<PrefabInstanceEntity> MakePrefabInstanceEntities(
    const World& ComponentSource,
    const PrefabTemplate& Template,
    const core::Uuid& InstanceRootUuid
);

struct PrefabComponent {
    core::PrefabPath Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PrefabSpawnOptions {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    // Empty keeps the prefab root's own.
    std::optional<core::Quat> Rotation;
    std::optional<core::Vec3> Scale;
    std::string Name;
    EntityRef Parent{};

    template <typename ComponentType, typename FieldType>
    PrefabSpawnOptions& SetRootField(FieldType ComponentType::* Field, std::type_identity_t<FieldType> Value) {
        RootSetters.emplace_back([Field, Copied = std::move(Value)](auto& Target, EntityId Root) {
            Target.template GetOrAdd<ComponentType>(Root).*Field = Copied;
        });
        return *this;
    }
    template <typename ComponentType>
    PrefabSpawnOptions& SetRootComponent(ComponentType Value) {
        RootSetters.emplace_back([Copied = std::move(Value)](auto& Target, EntityId Root) {
            Target.template AddOrReplace<ComponentType>(Root, Copied);
        });
        return *this;
    }

    std::vector<std::function<void(World&, EntityId)>> RootSetters;
};

struct PendingPrefabSpawn {
    core::PrefabPath Prefab;
    core::Uuid RootUuid{};
    PrefabSpawnOptions Options;
};

class PrefabLibrary {
public:
    void SetFileSystem(const platform::VirtualFileSystem* InFiles) noexcept {
        Files = InFiles;
    }

    [[nodiscard]] core::Result<std::shared_ptr<const PrefabTemplate>> GetOrLoad(
        const World& ComponentSource,
        const core::PrefabPath& Path
    );
    [[nodiscard]] std::shared_ptr<const PrefabTemplate> Find(const core::PrefabPath& Path) const {
        const auto Found = Templates.find(Path.GetPath());
        return Found != Templates.end() ? Found->second : nullptr;
    }
    // The next GetOrLoad of it reads the file again.
    void Forget(const core::PrefabPath& Path) {
        Templates.erase(Path.GetPath());
    }
    void Clear() noexcept {
        Templates.clear();
        NewlyReadPaths.clear();
    }

    // OutReparented: the scene's own entities that hung under a part the prefab no longer has, and hang higher up now.
    [[nodiscard]] core::Result<void> Reload(
        World& Target,
        const core::PrefabPath& Path,
        const core::Json& RootJson,
        std::vector<EntityId>* OutReparented = nullptr
    );
    // Also true for the base of a variant read before.
    [[nodiscard]] bool Contains(std::string_view Path) const;
    [[nodiscard]] std::vector<std::pair<std::string, u64>> ListContentHashes() const {
        std::vector<std::pair<std::string, u64>> Out;
        Out.reserve(Templates.size());
        for (const auto& [Path, Template] : Templates) {
            Out.emplace_back(Path, Template->ContentHash);
        }
        return Out;
    }
    [[nodiscard]] std::vector<std::string> TakeNewlyReadPaths() {
        return std::exchange(NewlyReadPaths, {});
    }

private:
    std::map<std::string, std::shared_ptr<const PrefabTemplate>, std::less<>> Templates;
    std::vector<std::string> NewlyReadPaths;
    const platform::VirtualFileSystem* Files = nullptr;
};

// Refuses root components that a live instance of the prefab cannot take because it has a parent.
[[nodiscard]] core::Result<void> CheckInstancesCanHold(
    const World& Source,
    const core::PrefabPath& Prefab,
    const core::Json& RootComponents
);

[[nodiscard]] core::Result<void> SpawnPrefabNow(World& Target, const PendingPrefabSpawn& Spawn);

[[nodiscard]] core::Result<void> ExpandPrefabInstance(World& Target, EntityId Root, const core::Json& SceneReferences);
[[nodiscard]] constexpr bool IsPrefabInstanceRootComponent(std::string_view Component) noexcept {
    return Component == "Transform" || Component == "ChildOf" || Component == "Prefab";
}
[[nodiscard]] bool IsReferenceField(const World& Source, std::string_view Component, std::string_view FieldName);
[[nodiscard]] core::Json TakeSceneReferences(core::Json& Components);
// The scene places an instance's root, not the prefab.
void ErasePlacement(core::Json& Transform);
[[nodiscard]] std::vector<core::Uuid> ListPrefabInstanceMembers(const World& Source, EntityId Root);
}  // namespace plana::world
