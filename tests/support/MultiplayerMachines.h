#pragma once

#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "PlayerJoin.h"
#include "plana/core/Math.h"
#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Multiplayer.h"
#include "plana/gameplay/Player.h"
#include "plana/net/LoopbackTransport.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::test {

inline const core::PersonId Ann{core::Uuid::FromName("plana://test/person/ann")};
inline const core::PersonId Ben{core::Uuid::FromName("plana://test/person/ben")};

// One PC of a multiplayer game with the person at it.
struct GameMachine final {
    std::unique_ptr<gameplay::IGameModule> Module;
    runtime::Runtime Engine;
    core::Vec2 Stick{0.0f, 0.0f};
    platform::KeySet KeysDown;

    GameMachine(
        std::unique_ptr<gameplay::IGameModule> InModule,
        const core::PersonId& Person,
        runtime::RuntimeConfig Config
    )
        : Module(std::move(InModule)) {
        Config.Person = Person;
        REQUIRE(Engine.Initialize(Config, Module.get()));
    }

    void StepFrame() {
        platform::InputFrame Frame{};
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.HasGamepadAnalog = true;
        Frame.RawLeftStick = Stick;
        Frame.KeysDown = KeysDown;
        Frame.AddKeyDownChanges(std::exchange(LastKeysDown, KeysDown));
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
    }

    [[nodiscard]] const world::World& World() const {
        return Engine.GetWorld();
    }
    [[nodiscard]] world::EntityId CharacterOf(const core::PersonId& Wanted) const {
        const auto* const Player = World().TryGet<gameplay::PlayerComponent>(runtime::FindPlayer(World(), Wanted));
        return Player != nullptr ? World().Resolve(Player->Controlled) : world::EntityId{};
    }
    [[nodiscard]] bool HasBothCharacters() const {
        return CharacterOf(Ann).IsValid() && CharacterOf(Ben).IsValid();
    }
    [[nodiscard]] core::WorldPosition64 PlaceOf(const core::PersonId& Wanted) const {
        const world::EntityId Character = CharacterOf(Wanted);
        REQUIRE(Character.IsValid());
        return World().Get<world::TransformComponent>(Character).Position;
    }
    [[nodiscard]] gameplay::MultiplayerResource State() const {
        return *World().TryGetResource<gameplay::MultiplayerResource>();
    }

private:
    platform::KeySet LastKeysDown;
};

// The machines of one game, joined by a network that delays and loses packets.
struct GameTable final {
    net::LoopbackNetwork Network{{.LatencySec = 0.03, .JitterSec = 0.01, .LossRate = 0.03f}};
    std::vector<GameMachine*> Running;
    net::NetAddress HostAddress;

    void Host(GameMachine& By) {
        std::unique_ptr<net::LoopbackTransport> Transport = Network.MakeTransport();
        HostAddress = Transport->GetAddress();
        REQUIRE(By.Engine.HostGameOver(std::move(Transport), 4u));
    }
    void Join(GameMachine& By) {
        REQUIRE(By.Engine.JoinGameOver(Network.MakeTransport(), HostAddress));
    }
    void Step() {
        Network.AdvanceTime(1.0 / 60.0);
        for (GameMachine* const Each : Running) {
            Each->StepFrame();
        }
    }
    [[nodiscard]] bool RunUntil(const std::function<bool()>& Reached, u32 MaxFrames = 600) {
        for (u32 Frame = 0; Frame < MaxFrames; ++Frame) {
            Step();
            if (Reached()) {
                return true;
            }
        }
        return false;
    }
    void Run(u32 Frames) {
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            Step();
        }
    }
};

}  // namespace plana::test
