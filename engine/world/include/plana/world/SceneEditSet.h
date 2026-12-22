#pragma once

#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"

namespace plana::world {

class World;

class SceneEditSet {
public:
    struct EntityEdits {
        bool Spawned = false;
        bool Destroyed = false;
        bool ReplacesFileEntry = false;
        core::Json Header = core::Json::MakeObject();
        std::map<std::string, core::Json> ChangedFields;
        std::set<std::string> RemovedComponents;
    };

    void RecordSpawn(const World& SourceWorld, EntityId Entity);
    void RecordFields(
        const World& SourceWorld,
        EntityId Entity,
        std::string_view Component,
        std::span<const std::string> Fields
    );
    void RecordName(const World& SourceWorld, EntityId Entity);
    void RecordComponentRemoved(const core::Uuid& EntityUuid, std::string_view Component);
    void RecordDestroyed(const core::Uuid& EntityUuid, std::string_view Name = {});
    void RecordDiscarded(const core::Uuid& EntityUuid);

    [[nodiscard]] bool IsEmpty() const noexcept {
        return Entities.empty();
    }
    [[nodiscard]] usize GetEntityCount() const noexcept {
        return Entities.size();
    }
    void Clear() noexcept {
        Entities.clear();
        NoteFilesWritten();
    }
    void NoteFilesWritten() noexcept {
        ++FileRevision;
    }
    [[nodiscard]] u64 GetFileRevision() const noexcept {
        return FileRevision;
    }
    [[nodiscard]] u64 GetRecordCount() const noexcept {
        return RecordCount;
    }

    [[nodiscard]] const std::map<core::Uuid, EntityEdits>& GetEntityEdits() const noexcept {
        return Entities;
    }
    [[nodiscard]] const EntityEdits* FindEntityEdits(const core::Uuid& EntityUuid) const;
    void SetEntityEdits(const core::Uuid& EntityUuid, EntityEdits Edits);

    // Picked and the edits a file saved with only those would miss: the new entities they point to, and the edits of
    // what the file still keeps under an entity they delete.
    [[nodiscard]] std::vector<core::Uuid> ListSavedWith(
        const core::Json& SceneRoot,
        std::span<const core::Uuid> Picked
    ) const;

    void ApplyTo(core::Json& SceneRoot, std::vector<core::Uuid>& OutSkipped) const;

    [[nodiscard]] core::Json Inspect() const;

    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<SceneEditSet> FromJson(const core::Json& Root);

private:
    std::map<core::Uuid, EntityEdits> Entities;
    u64 RecordCount = 0;
    u64 FileRevision = 0;
};

}  // namespace plana::world
