#pragma once

#include <optional>
#include <string>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::net {

// Every component and game resource with replicated fields, numbered the same way on every machine that runs the same
// game: a field travels as its number. For as long as the World it was made for.
class ReplicatedTypes {
public:
    struct Group {
        std::string Name;
        // Null for a game resource.
        const world::IComponentPool* Pool = nullptr;
        // The first field then says whether the entity has the component. A runtime component of an engine module has
        // none: it comes and goes with the component it belongs to.
        bool HasPresence = false;
        u32 FirstField = 0;
        u32 FieldCount = 0;
    };

    struct Field {
        u32 Group = 0;
        // Both are null for the presence of the component.
        const core::FieldDescriptor* Descriptor = nullptr;
        const core::FieldReplication* Replication = nullptr;
        core::FieldDecider DecidedBy = core::FieldDecider::Host;
    };

    struct TransformFields {
        u32 Position = 0;
        u32 Rotation = 0;
        u32 TeleportSerial = 0;

        [[nodiscard]] bool Contain(u32 Field) const noexcept {
            return Field == Position || Field == Rotation || Field == TeleportSerial;
        }
    };

    explicit ReplicatedTypes(const world::World& Source);

    [[nodiscard]] const std::vector<Group>& GetGroups() const noexcept {
        return Groups;
    }
    [[nodiscard]] const Group& GetGroup(u32 Index) const {
        return Groups.at(Index);
    }
    [[nodiscard]] const Field& GetField(u32 Index) const {
        return Fields.at(Index);
    }
    [[nodiscard]] u32 GetFieldCount() const noexcept {
        return static_cast<u32>(Fields.size());
    }
    [[nodiscard]] const TransformFields& GetTransform() const noexcept {
        return Transform;
    }
    // Two machines understand each other only with the same hash.
    [[nodiscard]] u64 GetHash() const noexcept {
        return Hash;
    }

private:
    void AddGroup(const core::TypeDescriptor& Type, const world::IComponentPool* Pool);

    std::vector<Group> Groups;
    std::vector<Field> Fields;
    TransformFields Transform;
    u64 Hash = 0;
};

}  // namespace plana::net
