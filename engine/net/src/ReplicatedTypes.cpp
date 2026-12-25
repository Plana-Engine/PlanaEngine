#include "plana/net/ReplicatedTypes.h"

#include <algorithm>
#include <format>

#include "plana/core/Assert.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"

namespace plana::net {

namespace {

[[nodiscard]] bool HasReplicatedField(const core::TypeDescriptor& Type) {
    return std::ranges::any_of(Type.Fields, [](const core::FieldDescriptor& Field) {
        return Field.Replication.has_value();
    });
}

// Bumped whenever the layout of a packet changes.
constexpr u32 ProtocolVersion = 1;

}  // namespace

ReplicatedTypes::ReplicatedTypes(const world::World& Source) {
    for (const core::TypeDescriptor* const Type : Source.GetRegisteredComponents()) {
        if (HasReplicatedField(*Type)) {
            AddGroup(*Type, Source.FindPoolByName(Type->Name));
        }
    }
    std::vector<const core::TypeDescriptor*> Resources;
    for (const world::GameResourceSlot& Slot : Source.GetGameResources()) {
        Resources.push_back(Slot.Descriptor);
    }
    std::ranges::sort(Resources, {}, &core::TypeDescriptor::Name);
    for (const core::TypeDescriptor* const Type : Resources) {
        if (HasReplicatedField(*Type)) {
            AddGroup(*Type, nullptr);
        }
    }

    std::string Description = std::format("{}\n", ProtocolVersion);
    for (const Field& Entry : Fields) {
        const std::string& GroupName = Groups[Entry.Group].Name;
        if (Entry.Descriptor == nullptr) {
            Description += std::format("{}\n", GroupName);
            continue;
        }
        const core::FieldDescriptor& Descriptor = *Entry.Descriptor;
        Description += std::format(
            "{}.{} {} {} {} {}",
            GroupName,
            Descriptor.CppName,
            static_cast<u32>(Descriptor.Kind),
            static_cast<u32>(Descriptor.ElementKind),
            static_cast<u32>(Entry.DecidedBy),
            Entry.Replication->Rule.Precision
        );
        for (const core::EnumEntry& Option : Descriptor.EnumOptions) {
            Description += std::format(" {}", Option.Name);
        }
        Description += '\n';
    }
    Hash = core::HashString64(Description);
}

void ReplicatedTypes::AddGroup(const core::TypeDescriptor& Type, const world::IComponentPool* Pool) {
    const bool HasPresence = Pool != nullptr && !Pool->HasWriteOwner();
    const auto GroupIndex = static_cast<u32>(Groups.size());
    const u32 FirstField = GetFieldCount();
    if (HasPresence) {
        Fields.push_back(Field{.Group = GroupIndex});
    }
    for (const core::FieldDescriptor& Descriptor : Type.Fields) {
        if (!Descriptor.Replication.has_value()) {
            continue;
        }
        const core::FieldDecider DecidedBy = Descriptor.Replication->Rule.DecidedBy;
        PLANA_VERIFY(
            Pool != nullptr || DecidedBy == core::FieldDecider::Host,
            "{}.{}: no machine owns a game resource, so the host decides its fields",
            Type.Name,
            Descriptor.CppName
        );
        if (Type.Name == core::ReflectedName<world::TransformComponent>()) {
            const u32 Index = GetFieldCount();
            if (Descriptor.CppName == "Position") {
                Transform.Position = Index;
            } else if (Descriptor.CppName == "Rotation") {
                Transform.Rotation = Index;
            } else if (Descriptor.CppName == "TeleportSerial") {
                Transform.TeleportSerial = Index;
            }
        }
        Fields.push_back(
            Field{
                .Group = GroupIndex,
                .Descriptor = &Descriptor,
                .Replication = &*Descriptor.Replication,
                .DecidedBy = DecidedBy,
            }
        );
    }
    Groups.push_back(
        Group{
            .Name = Type.Name,
            .Pool = Pool,
            .HasPresence = HasPresence,
            .FirstField = FirstField,
            .FieldCount = GetFieldCount() - FirstField,
        }
    );
}

}  // namespace plana::net
