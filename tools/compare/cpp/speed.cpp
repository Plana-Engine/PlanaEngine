// The same steps as in tools/compare/examples/speed.rs, with the C++ engine: the best time of each step in ms.
#include <chrono>
#include <cstdio>
#include <optional>
#include <vector>

#include "plana/core/Json.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr u32 Count = 100'000;
constexpr u32 Rounds = 7;

struct Step {
    const char* Name;
    f64 BestMs = 1.0e9;
};
std::vector<Step> Steps;

template <typename Work>
void Measure(const char* Name, Work&& Run) {
    const auto Start = std::chrono::steady_clock::now();
    Run();
    const f64 Ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - Start).count();
    for (Step& Known : Steps) {
        if (Known.Name == Name) {
            Known.BestMs = std::min(Known.BestMs, Ms);
            return;
        }
    }
    Steps.push_back({Name, Ms});
}

}  // namespace

int main() {
    f64 Sum = 0.0;
    for (u32 Round = 0; Round < Rounds; ++Round) {
        world::World World;
        std::vector<world::EntityId> Entities;
        Measure("spawn", [&] {
            for (u32 Index = 0; Index < Count; ++Index) {
                const world::EntityId Entity = World.Spawn("object");
                World.AddOrReplace<world::TransformComponent>(
                    Entity, world::TransformComponent{.Position = {static_cast<f64>(Index % 316u), 0.0, 1.0}}
                );
                Entities.push_back(Entity);
            }
        });
        for (u32 Index = 0; Index < Count; ++Index) {
            if (Index % 100u == 0u) {
                World.AddOrReplace<world::TagComponent>(Entities[Index]);
            }
            if (Index % 10u != 0u) {
                World.AddOrReplace<world::ChildOfComponent>(
                    Entities[Index], world::ChildOfComponent{.Parent = World.MakeRef(Entities[Index - Index % 10u])}
                );
            }
        }
        Measure("first sync", [&] { World.SyncTransforms(); });
        Measure("read all", [&] {
            World.Each<world::TransformComponent>([&](world::EntityId, const world::TransformComponent& Local) {
                Sum += Local.Position.X;
            });
        });
        Measure("read two of all", [&] {
            World.Each<world::TransformComponent, world::GlobalTransformComponent>(
                [&](world::EntityId, const world::TransformComponent& Local, const world::GlobalTransformComponent& Global) {
                    Sum += Local.Position.X + Global.Position.X;
                }
            );
        });
        Measure("read few of all", [&] {
            World.Each<world::TransformComponent, world::TagComponent>(
                [&](world::EntityId, const world::TransformComponent& Local, const world::TagComponent&) {
                    Sum += Local.Position.X;
                }
            );
        });
        Measure("get by entity", [&] {
            for (const world::EntityId Entity : Entities) {
                Sum += World.Get<world::TransformComponent>(Entity).Position.X;
            }
        });
        Measure("sync, nothing moved", [&] { World.SyncTransforms(); });
        Measure("move all", [&] {
            for (const world::EntityId Entity : Entities) {
                auto Edited = World.Get<world::TransformComponent>(Entity);
                Edited.Position.Y += 0.01;
                World.Set(Entity, Edited);
            }
        });
        Measure("sync, all moved", [&] { World.SyncTransforms(); });
        std::optional<world::World::Snapshot> Saved;
        Measure("capture", [&] { Saved.emplace(*World.CaptureSnapshot()); });
        Measure("restore", [&] { static_cast<void>(World.RestoreSnapshot(*Saved)); });
        Measure("despawn 100", [&] {
            for (u32 Index = 0; Index < 100u; ++Index) {
                World.Despawn(Entities[Index * 10u]);
            }
        });
        Measure("clear", [&] { World.Clear(); });
    }
    for (const Step& Known : Steps) {
        std::printf("%s\t%.3f\n", Known.Name, Known.BestMs);
    }
    std::fprintf(stderr, "%f\n", Sum);
}
