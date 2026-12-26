#pragma once

#include <concepts>
#include <optional>
#include <source_location>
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

struct NoOwnerKey {};
template <typename AccessType>
struct WriteKeyOf {
    using Type = NoOwnerKey;
};
template <OwnedComponent AccessType>
struct WriteKeyOf<AccessType> {
    using Type = typename AccessType::WriteKey;
};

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

template <typename... WriteTypes>
class DeclaredCommands {
public:
    explicit DeclaredCommands(Commands& InTarget) noexcept
        : Target(&InTarget) {}

    EntityRef SpawnPrefab(const core::PrefabPath& Prefab, PrefabSpawnOptions Options = {}) {
        return Target->SpawnPrefab(Prefab, std::move(Options));
    }
    [[nodiscard]] const PrefabSpawnOptions* FindPendingSpawn(const EntityRef& Root) const noexcept {
        return Target->FindPendingSpawn(Root);
    }
    void Despawn(const CommandTarget& Entity) {
        Target->Despawn(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires(std::is_same_v<ComponentType, WriteTypes> || ...)
    void Insert(const CommandTarget& Entity, ComponentType Value) {
        Target->Insert(Entity, std::move(Value));
    }
    template <ReflectableComponent ComponentType>
        requires(std::is_same_v<ComponentType, WriteTypes> || ...)
    void Remove(const CommandTarget& Entity) {
        Target->template Remove<ComponentType>(Entity);
    }

private:
    Commands* Target = nullptr;
};

template <typename... ReadTypes, typename... WriteTypes, typename... SendTypes, typename... TakeTypes>
class SystemWorld<Reads<ReadTypes...>, Writes<WriteTypes...>, Sends<SendTypes...>, Takes<TakeTypes...>> {
public:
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
        ((!EngineService<WriteTypes> || WritableService<WriteTypes>) && ...),
        "Writes<> lists an engine service, whose state a rewind would leave out. Keep what a tick changes in a "
        "component or a World resource and list the service in Reads<> (AGENTS.md rule `ecs-state-placement`, "
        "plana/world/EngineService.h)"
    );
    static_assert(
        !(TuningResource<WriteTypes> || ...),
        "a tuning resource is only read (Reads<>): its values change only through its tuning domain (tuning_patch, "
        "its tuning file), never in a system (plana/world/TuningResource.h)"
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
    template <typename AccessType>
    using Access = std::conditional_t<CanWrite<AccessType>, ComponentAccess<AccessType>&, const AccessType&>;

    explicit SystemWorld(World& InTarget) noexcept
        requires std::same_as<WriteKey, NoOwnerKey>
        : Target(&InTarget) {}
    SystemWorld(World& InTarget, const WriteKey&) noexcept
        requires(!std::same_as<WriteKey, NoOwnerKey>)
        : Target(&InTarget) {}

    template <typename WiderReads, typename WiderWrites, typename WiderSends, typename WiderTakes>
        requires(
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanRead<ReadTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanWrite<WriteTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanSend<SendTypes> && ...) &&
            (SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>::template CanTake<TakeTypes> && ...)
        )
    // NOLINTNEXTLINE(google-explicit-constructor): narrowing a wider view to a stricter subset of access
    SystemWorld(const SystemWorld<WiderReads, WiderWrites, WiderSends, WiderTakes>& Wider) noexcept
        : Target(Wider.Target) {}

    [[nodiscard]] bool IsAlive(EntityId Entity) const noexcept {
        return Target->IsAlive(Entity);
    }
    [[nodiscard]] bool IsSpawnedAtRuntime(EntityId Entity) const noexcept {
        return Target->IsSpawnedAtRuntime(Entity);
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
    [[nodiscard]] const std::string& GetSceneName() const noexcept {
        return Target->GetSceneName();
    }
    [[nodiscard]] u32 GetLocalPeer() const noexcept {
        return Target->GetLocalPeer();
    }
    // Whether this machine decides the rules of the game: always, except on a machine that joined another's game.
    [[nodiscard]] bool IsHost() const noexcept {
        return Target->IsHost();
    }
    // Another machine moves it; here it only follows. Needs no Reads: it changes only between ticks.
    [[nodiscard]] bool IsSteeredElsewhere(EntityId Entity) const noexcept {
        return Target->IsSteeredElsewhere(Entity);
    }
    [[nodiscard]] DeclaredCommands<WriteTypes...> GetCommands() const noexcept {
        return DeclaredCommands<WriteTypes...>(Target->GetCommands());
    }

    template <ValueComponent ComponentType>
        requires CanWrite<ComponentType>
    void Set(
        EntityId Entity,
        const ComponentType& Value,
        std::source_location Where = std::source_location::current()
    ) const {
        Target->SetComponent(Entity, Value, Where);
    }

    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] std::conditional_t<CanWrite<ComponentType>, ComponentAccess<ComponentType>*, const ComponentType*>
    TryGet(EntityId Entity) const noexcept {
        if constexpr (CanWrite<ComponentType>) {
            return Target->template TryGetMutable<ComponentType>(Entity);
        } else {
            return std::as_const(*Target).template TryGet<ComponentType>(Entity);
        }
    }
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] std::conditional_t<CanWrite<ComponentType>, ComponentAccess<ComponentType>*, const ComponentType*>
    TryGet(const EntityRef& Ref) const noexcept {
        return TryGet<ComponentType>(Resolve(Ref));
    }
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] Access<ComponentType> Get(
        EntityId Entity,
        std::source_location Where = std::source_location::current()
    ) const noexcept {
        auto* const Found = TryGet<ComponentType>(Entity);
        if (Found == nullptr) [[unlikely]] {
            Target->FailMissing(Entity, ComponentType::DescribeType().Name, Where);
        }
        return *Found;
    }
    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] bool Has(EntityId Entity) const noexcept {
        return Target->template Has<ComponentType>(Entity);
    }

    template <ReflectableComponent... ComponentTypes, typename FunctionType>
        requires(sizeof...(ComponentTypes) > 0 && (CanRead<ComponentTypes> && ...))
    void Each(FunctionType&& Function) const {
        auto Forward = [&Function](EntityId Entity, auto&... Components) {
            Function(Entity, static_cast<Access<ComponentTypes>>(Components)...);
        };
        World::EachIn<ComponentTypes...>(*Target, Forward);
    }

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

    template <RuntimeComponent RuntimeType>
        requires(CanWrite<RuntimeType> && CanRead<typename RuntimeType::RuntimeOf>)
    [[nodiscard]] ComponentAccess<RuntimeType>* TryGetOrAddRuntime(EntityId Entity) const {
        return Target->template TryGetOrAddRuntimeComponent<RuntimeType>(Entity);
    }

    template <typename ResourceType>
        requires(
            (WorldResource<ResourceType> || EngineService<ResourceType> || TuningResource<ResourceType>) &&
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
    template <typename ResourceType>
        requires(
            (WorldResource<ResourceType> || EngineService<ResourceType> || TuningResource<ResourceType>) &&
            CanRead<ResourceType> && !std::is_same_v<ResourceType, DebugDrawBuffer>
        )
    [[nodiscard]] std::conditional_t<CanWrite<ResourceType>, ResourceType*, const ResourceType*>
    TryGetResource() const noexcept {
        return Target->template TryGetResource<ResourceType>();
    }
    template <TuningResource TuningType>
        requires CanRead<TuningType>
    [[nodiscard]] u64 GetTuningRevision() const noexcept {
        return Target->template GetTuningRevision<TuningType>();
    }

    [[nodiscard]] core::RandomStream MakeTickRandom(const core::Uuid& Entity, u64 Salt = 0) const noexcept
        requires CanRead<FixedTime>
    {
        return core::RandomStream::FromKeys(
            {Target->GetRandomSeed(), GetResource<FixedTime>().Tick, Entity.High, Entity.Low, Salt}
        );
    }

    template <ReflectableComponent ComponentType>
        requires CanRead<ComponentType>
    [[nodiscard]] core::Result<ComponentType> ReadPrefabRoot(const core::PrefabPath& Prefab) const {
        return Target->template ReadPrefabRoot<ComponentType>(Prefab);
    }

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

    template <ReflectableRequest RequestType>
        requires CanSend<RequestType>
    void SendRequest(RequestType Request) const {
        Target->SendRequest(std::move(Request));
    }
    template <ReflectableRequest RequestType>
        requires CanTake<RequestType>
    [[nodiscard]] std::vector<RequestType> TakeRequests() const {
        return Target->template TakeRequests<RequestType>();
    }
    template <ReflectableRequest RequestType>
        requires CanTake<RequestType>
    [[nodiscard]] std::optional<RequestType> TakeLastRequest() const {
        return Target->template TakeLastRequest<RequestType>();
    }

    [[nodiscard]] static SystemAccess ReadAccess() {
        return world::Access<ReadTypes...>();
    }
    [[nodiscard]] static SystemAccess WriteAccess() {
        return world::Access<WriteTypes...>();
    }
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
            return core::ReflectedName<ResourceType>();
        }
    }

    World* Target = nullptr;
};

// Has no default, so a placement that names no stage does not compile.
template <SchedulerStage StageType>
struct RequiredStage {
    StageType Value;

    constexpr RequiredStage(StageType InValue) noexcept  // NOLINT(google-explicit-constructor)
        : Value(InValue) {}
    constexpr operator StageType() const noexcept {  // NOLINT(google-explicit-constructor)
        return Value;
    }
};

// Within its stage a system runs after the systems that write what it reads. After and Before order what the declared
// access cannot: both write the same data, each reads what the other writes, or the value of the last tick is wanted.
template <SchedulerStage StageType>
struct BasicSystemPlacement {
    std::string Name{};
    RequiredStage<StageType> Stage;
    std::vector<std::string> After{};
    std::vector<std::string> Before{};
    WriteScope WritesOnly{};
    WhilePaused InPause = WhilePaused::Stops;
    RunsOn Machines = RunsOn::EveryMachine;
};
using SystemPlacement = BasicSystemPlacement<SystemStage>;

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
        .WritesOnly = Placement.WritesOnly,
        .InPause = Placement.InPause,
        .Machines = Placement.Machines,
        .Run = [Run, Keys...](BasicSystemContext<StageType>& Context) {
            ViewType View(*Context.TargetWorld, Keys...);
            Run(View);
        },
    };
}

}  // namespace plana::world
