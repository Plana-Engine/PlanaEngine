#pragma once

#include <array>
#include <optional>
#include <tuple>

#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

template <ValueComponent... Types>
struct TransformInputs {
    using ReadAccess = Reads<Types...>;
    using Revisions = std::array<u64, sizeof...(Types)>;

    explicit TransformInputs(World& Owner)
        : Pools(Owner.RegisterComponent<Types>()...) {}

    [[nodiscard]] Revisions GetRevisions() const {
        return {std::get<const ComponentPool<Types>&>(Pools).GetRevision()...};
    }

    std::tuple<const ComponentPool<Types>&...> Pools;
};

class TransformSyncCache {
    using Inputs = TransformInputs<
        TransformComponent,
        ChildOfComponent,
        BoneSocketRuntimeComponent,
        FollowLagRuntimeComponent,
        VisibilityComponent>;

public:
    static constexpr std::string_view ServiceName = "TransformSyncCache";
    static constexpr bool OutsideSimulation = true;
    using ReadAccess = Inputs::ReadAccess;

    explicit TransformSyncCache(World& Owner)
        : Sources(Owner) {}

    [[nodiscard]] bool Refresh() {
        const auto Current = Sources.GetRevisions();
        if (Previous == Current) {
            return false;
        }
        Previous = Current;
        return true;
    }

    void Invalidate() {
        Previous.reset();
    }

private:
    Inputs Sources;
    std::optional<Inputs::Revisions> Previous;
};

using TransformSyncWorld = SystemWorld<
    TransformSyncCache::ReadAccess,
    Writes<GlobalTransformComponent, GlobalVisibilityComponent, TransformSyncCache>>;

void SyncTransforms(TransformSyncWorld TargetWorld);

}  // namespace plana::world
