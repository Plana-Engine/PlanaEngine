#pragma once

#include <concepts>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Random.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EngineService.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorldFwd.h"
#include "plana/world/Time.h"
#include "plana/world/TuningResource.h"
#include "plana/world/World.h"

namespace plana::world {

// What an owned Writes<> type needs its view to be made with (OwnedComponent: its module's WriteKey); NoOwnerKey for
// every other type.
struct NoOwnerKey {};
template <typename AccessType>
struct WriteKeyOf {
    using Type = NoOwnerKey;
};
template <OwnedComponent AccessType>
struct WriteKeyOf<AccessType> {
    using Type = typename AccessType::WriteKey;
};

// The key of the first owned type among AccessTypes, or NoOwnerKey.
template <typename... AccessTypes>
struct FirstWriteKeyOf {
    using Type = NoOwnerKey;
};
template <typename FirstType, typename... RestTypes>
struct FirstWriteKeyOf<FirstType, RestTypes...> {
    using Type = std::conditional_t<
        std::same_as<typename WriteKeyOf<FirstType>::Type, NoOwnerKey>,
        typename FirstWriteKeyOf<RestTypes...>::Type,
        typename WriteKeyOf<FirstType>::Type>;
};

// world::Commands as a system view hands it out: component inserts and removals only for the types its Writes<> lists.
template <typename... WriteTypes>
class DeclaredCommands {
public:
    explicit DeclaredCommands(Commands& InTarget) noexcept
        : Target(&InTarget) {}

    EntityRef SpawnPrefab(const core::PrefabPath& Prefab, PrefabSpawnOptions Options = {}) {
        return Target->SpawnPrefab(Prefab, std::move(Options));
    }
    void Despawn(EntityId Entity) {
        Target->Despawn(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires(std::is_same_v<ComponentType, WriteTypes> || ...)
    void Insert(EntityId Entity, ComponentType Value) {
        Target->Insert(Entity, std::move(Value));
    }
    template <ReflectableComponent ComponentType>
        requires(std::is_same_v<ComponentType, WriteTypes> || ...)
    void Remove(EntityId Entity) {
        Target->template Remove<ComponentType>(Entity);
    }

private:
    Commands* Target = nullptr;
};

// The one view every system body gets instead of the World (AGENTS.md rule `scheduled-systems`): the components,
// resources, engine services (plana/world/EngineService.h) and messages its Reads<>/Writes<> declare, the requests its
// Sends<>/Takes<> declare, and entity lookups. A Reads type arrives const, so writing it does not compile; an
// undeclared type does not compile at all. There is no way to get the World back out.
//   using SyncWorld = world::SystemWorld<world::Reads<RagdollComponent>, world::Writes<TransformComponent>>;
//   void SyncRagdolls(SyncWorld& World);
// Writing engine state one module owns (an OwnedComponent in Writes<>) needs that module's WriteKey to make the view
// (world::MakeSystem), so only the owner module can register such a system (AGENTS.md rule `write-owner`).
// A view converts implicitly to one that declares a subset of its access, so a helper takes only what it touches:
//   void SyncOneRagdoll(world::SystemWorld<world::Reads<>, world::Writes<TransformComponent>> World);
// Views are two pointers wide: helpers take them by value.
template <typename... ReadTypes, typename... WriteTypes, typename... SendTypes, typename... TakeTypes>
class SystemWorld<Reads<ReadTypes...>, Writes<WriteTypes...>, Sends<SendTypes...>, Takes<TakeTypes...>> {
public:
    // The WriteKey this view is made with: the owner module's key when Writes<> lists engine state it owns.
    using WriteKey = typename FirstWriteKeyOf<WriteTypes...>::Type;

private:
    static_assert(
        ((std::same_as<typename WriteKeyOf<WriteTypes>::Type, NoOwnerKey> ||
          std::same_as<typename WriteKeyOf<WriteTypes>::Type, WriteKey>) &&
         ...),
        "Writes<> lists engine state of two modules; a system writes the owned components of one module only "
        "(AGENTS.md rule `write-owner`)"
    );
    static_assert(
        !(TuningResource<WriteTypes> || ...),
        "a tuning resource is only read (Reads<>): its values change only through its tuning domain (tuning_patch, "
        "its config file), never in a system (plana/world/TuningResource.h)"
    );

public:
    template <typename AccessType>
    static constexpr bool CanWrite = (std::is_same_v<AccessType, WriteTypes> || ...);
    template <typename AccessType>
    static constexpr bool CanRead = CanWrite<AccessType> || (std::is_same_v<AccessType, ReadTypes> || ...);
    template <typename RequestType>
    static constexpr bool CanSend = (std::is_same_v<RequestType, SendTypes> || ...);
    template <typename RequestType>
    static constexpr bool CanTake = (std::is_same_v<RequestType, TakeTypes> || ...);
    // Writable in place: a Writes type other than an IndexedComponent (ChildOf, changed only by replacing it).
    template <typename AccessType>
    static constexpr bool CanWriteInPlace = CanWrite<AccessType> && !IndexedComponent<AccessType>;
    // AccessType& for a type writable in place, const AccessType& otherwise.
    template <typename AccessType>
    using Access = std::conditional_t<CanWriteInPlace<AccessType>, AccessType&, const AccessType&>;

    explicit SystemWorld(World& InTarget) noexcept
        requires std::same_as<WriteKey, NoOwnerKey>
        : Target(&InTarget) {}
    SystemWorld(World& InTarget, const WriteKey& /*Key*/) noexcept
        requires(!std::same_as<WriteKey, NoOwnerKey>)
        : Target(&InTarget) {}

    // A view of a subset of Wider's access (helpers that touch less than the system).
    template <typename WiderReads, typename WiderWrites, typename WiderSends, typename WiderTakes>
        requires(
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanRead<ReadTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanWrite<WriteTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanSend<SendTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanTake<TakeTypes> && ...)
        )
    // Implicit: narrowing a view to a helper's declaration is meant to happen at the call.
    SystemWorld(const SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>& Wider) noexcept
        : Target(Wider.Target) {}

    // --- Entities ---
    [[nodiscard]] bool IsAlive(EntityId Entity) const noexcept {
        return Target->IsAlive(Entity);
    }
    [[nodiscard]] EntityId Resolve(const EntityRef& Ref) const noexcept {
        return Target->Resolve(Ref);
    }
    [[nodiscard]] EntityRef MakeRef(EntityId Entity) const noexcept {
        return Target->MakeRef(Entity);
    }
    [[nodiscard]] core::Uuid GetUuid(EntityId Entity) const noexcept {
        return Target->GetUuid(Entity);
    }
    // The loaded scene's name (World::GetSceneName), for messages.
    [[nodiscard]] const std::string& GetSceneName() const noexcept {
        return Target->GetSceneName();
    }
    // Deferred structural changes (world::Commands), applied at the next sync point (World::ApplyCommands). Game code
    // makes entities only as prefabs: GetCommands().SpawnPrefab(prefabs::Name(), Options);
    // GetCommands().Despawn(Entity) despawns Entity with its children; GetCommands().Insert(Entity, Value) and
    // Remove<ComponentType>(Entity) change the components of a type in Writes<>.
    [[nodiscard]] DeclaredCommands<WriteTypes...> GetCommands() const noexcept {
        return DeclaredCommands<WriteTypes...>(Target->GetCommands());
    }

    // --- Components ---
    // nullptr when the entity is invalid, destroyed or has no such component.
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] std::conditional_t<CanWriteInPlace<ComponentType>, ComponentType*, const ComponentType*> TryGet(
        EntityId Entity
    ) const noexcept {
        if constexpr (CanWriteInPlace<ComponentType>) {
            return Target->template TryGetMutable<ComponentType>(Entity);
        } else {
            return std::as_const(*Target).template TryGet<ComponentType>(Entity);
        }
    }
    // The entity's component where it must be there (World::Get): a missing one fails PLANA_VERIFY.
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] Access<ComponentType> Get(EntityId Entity) const noexcept {
        auto* const Found = TryGet<ComponentType>(Entity);
        PLANA_VERIFY(Found != nullptr, "entity has no {}", ComponentType::DescribeType().Name);
        return *Found;
    }
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] bool Has(EntityId Entity) const noexcept {
        return Target->template Has<ComponentType>(Entity);
    }

    // Every entity holding all ComponentTypes, in ascending EntityId order: Function(EntityId, Access<Types>...).
    // Entities cannot be created or destroyed inside (queue them with GetCommands()).
    template <ReflectableComponent... ComponentTypes, typename FunctionType>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    void Each(FunctionType&& Function) const {
        auto Forward = [&Function](EntityId Entity, Access<ComponentTypes>... Components) {
            Function(Entity, Components...);
        };
        World::EachIn<ComponentTypes...>(*Target, Forward);
    }

    // The first entity holding all ComponentTypes for which Predicate(EntityId, const ComponentTypes&...) is true, or
    // an invalid EntityId (World::Find). Without Predicate, the first entity holding them all.
    template <ReflectableComponent... ComponentTypes, typename PredicateType>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    [[nodiscard]] EntityId Find(PredicateType&& Predicate) const {
        return std::as_const(*Target).template Find<ComponentTypes...>(Predicate);
    }
    template <ReflectableComponent... ComponentTypes>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    [[nodiscard]] EntityId Find() const {
        return std::as_const(*Target).template Find<ComponentTypes...>();
    }

    // The children of Entity in the order they were attached (World::ChildrenOf).
    [[nodiscard]] std::span<const EntityId> ChildrenOf(EntityId Entity) const noexcept
        requires CanRead<ChildOfComponent>
    {
        return Target->ChildrenOf(Entity);
    }

    // The writable RuntimeType of an entity holding RuntimeType::RuntimeOf (World::RuntimeOf), or nullptr.
    template <RuntimeComponent RuntimeType>
        requires(CanWrite<RuntimeType> && CanRead<typename RuntimeType::RuntimeOf>)
    [[nodiscard]] RuntimeType* RuntimeOf(EntityId Entity) const {
        return Target->template RuntimeOfMutable<RuntimeType>(Entity);
    }

    // --- Resources and engine services ---
    // A World resource (FixedTime, a game resource, a tuning resource) or engine service (PhysicsWorld, the World's
    // DebugDrawBuffer) the view declares.
    template <typename ResourceType>
        requires(
            (NamedResource<ResourceType> || EngineService<ResourceType> || TuningResource<ResourceType>) &&
            CanRead<ResourceType>
        )
    [[nodiscard]] Access<ResourceType> GetResource() const noexcept {
        if constexpr (std::is_same_v<ResourceType, DebugDrawBuffer>) {
            return Target->GetDebugDraw();
        } else {
            auto* const Found = Target->template TryGetResource<ResourceType>();
            PLANA_VERIFY(Found != nullptr, "resource '{}' is not in this World", NameOf<ResourceType>());
            return *Found;
        }
    }
    // The same, or nullptr while the World has none (a resource set only sometimes, like ActiveCamera).
    template <typename ResourceType>
        requires(
            (NamedResource<ResourceType> || EngineService<ResourceType> || TuningResource<ResourceType>) &&
            CanRead<ResourceType>
        )
    [[nodiscard]] std::conditional_t<CanWrite<ResourceType>, ResourceType*, const ResourceType*>
    TryGetResource() const noexcept {
        return Target->template TryGetResource<ResourceType>();
    }
    // Raised by every change of a tuning resource this system reads, so a cache built from it rebuilds on a change.
    template <TuningResource TuningType>
        requires CanRead<TuningType>
    [[nodiscard]] u64 GetResourceRevision() const noexcept {
        return Target->template GetResourceRevision<TuningType>();
    }

    // Deterministic random numbers with no carried state, so replays, rewinds and every network peer draw the same
    // values: the stream depends only on the world seed, the tick, the entity and Salt (pick a different Salt per use,
    // e.g. a hash of "spawn_offset"). Never use <random>, std::rand or the clock in simulation code.
    [[nodiscard]] core::RandomStream MakeTickRandom(const core::Uuid& Entity, u64 Salt = 0) const noexcept
        requires CanRead<FixedTime>
    {
        return core::RandomStream::FromKeys(
            {Target->GetDeterministicSeed(), GetResource<FixedTime>().Tick, Entity.High, Entity.Low, Salt}
        );
    }

    // --- Messages ---
    // What happened this tick (plana/world/Message.h): MessageType in Reads<> to read, in Writes<> to write. The
    // scheduler runs this system after every writer of a message it reads.
    template <ReflectableMessage MessageType>
        requires CanRead<MessageType>
    [[nodiscard]] std::span<const MessageType> ReadMessages() const {
        return std::as_const(*Target).template ReadMessages<MessageType>();
    }
    template <ReflectableMessage MessageType>
        requires CanWrite<MessageType>
    void WriteMessage(MessageType Message) const {
        Target->WriteMessage(std::move(Message));
    }

    // --- Requests ---
    // A one-shot command (World::SendRequest) to the system that takes RequestType: RequestType in Sends<>.
    template <ReflectableRequest RequestType>
        requires CanSend<RequestType>
    void SendRequest(RequestType Request) const {
        Target->SendRequest(std::move(Request));
    }
    // Every pending RequestType in the order sent (World::TakeRequests): RequestType in Takes<>.
    template <ReflectableRequest RequestType>
        requires CanTake<RequestType>
    [[nodiscard]] std::vector<RequestType> TakeRequests() const {
        return Target->template TakeRequests<RequestType>();
    }

    // The Reads<>/Writes<> lists as the scheduler's access names (SystemDescription::Reads / Writes).
    [[nodiscard]] static SystemAccess ReadAccess() {
        return world::Access<ReadTypes...>();
    }
    [[nodiscard]] static SystemAccess WriteAccess() {
        return world::Access<WriteTypes...>();
    }
    // The Sends<>/Takes<> lists (SystemDescription::Sends / Takes).
    [[nodiscard]] static SystemAccess SendAccess() {
        return world::Access<SendTypes...>();
    }
    [[nodiscard]] static SystemAccess TakeAccess() {
        return world::Access<TakeTypes...>();
    }

private:
    template <typename, typename, typename, typename>
    friend class SystemWorld;

    template <typename ResourceType>
    [[nodiscard]] static constexpr std::string_view NameOf() noexcept {
        if constexpr (EngineService<ResourceType>) {
            return ResourceType::ServiceName;
        } else if constexpr (TuningResource<ResourceType>) {
            return ResourceType::TuningName;
        } else {
            return ResourceType::ResourceName;
        }
    }

    World* Target = nullptr;
};

// Name, stage and order of a system (engine: MakeSystem; game: gameplay::GameSystemRegistrar::Add). What it reads and
// writes comes from its view.
template <SchedulerStage StageType>
struct BasicSystemPlacement {
    // Unique "<module>.<system>" name, e.g. "physics.sync_to_world" or "first_person_sample.fire_projectiles".
    std::string Name{};
    StageType Stage = StagesOf<StageType>.front();
    // Same meaning as SystemDescription::After / Before.
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
};
using SystemPlacement = BasicSystemPlacement<SystemStage>;

// The SystemDescription of a free function taking its view: Reads/Writes come from ViewType, and the view is made
// with Keys (its module's WriteKey when it writes engine state the module owns). Called from the owner module's src/,
// the only place its WriteKey exists. A braced placement is the game World's (SystemStage); another World's scheduler
// names its stage type (MakeSystem<UiStage>(...)).
template <SchedulerStage StageType = SystemStage, typename ViewType, typename... KeyTypes>
[[nodiscard]] BasicSystemDescription<StageType> MakeSystem(
    const BasicSystemPlacement<StageType>& Placement,
    void (*Run)(ViewType&),
    const KeyTypes&... Keys
) {
    return BasicSystemDescription<StageType>{
        .Name = Placement.Name,
        .Stage = Placement.Stage,
        .After = Placement.After,
        .Before = Placement.Before,
        .Reads = ViewType::ReadAccess(),
        .Writes = ViewType::WriteAccess(),
        .Sends = ViewType::SendAccess(),
        .Takes = ViewType::TakeAccess(),
        .Run = [Run, Keys...](BasicSystemContext<StageType>& Context) {
            ViewType View(*Context.TargetWorld, Keys...);
            Run(View);
        },
    };
}

}  // namespace plana::world
