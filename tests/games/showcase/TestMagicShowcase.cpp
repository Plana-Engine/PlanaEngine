#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/games/showcase/ShowcaseModule.h"
#include "plana/games/showcase/magic_showcase/FilmShots.h"
#include "plana/games/showcase/magic_showcase/SpellCast.h"
#include "plana/games/showcase/magic_showcase/TimedEffects.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;
using namespace plana::games::showcase;

namespace {

struct FilmState {
    u32 HeldPieces = 0;
    u32 LoosePieces = 0;
    u32 Bolts = 0;
    f32 TimeSec = 0.0f;
};

[[nodiscard]] FilmState ReadFilm(const world::World& World) {
    FilmState State{};
    World.Each<BreakAwayComponent>([&](world::EntityId /*Entity*/, const BreakAwayComponent& Piece) {
        (Piece.Loose ? State.LoosePieces : State.HeldPieces) += 1u;
    });
    World.Each<SpellBoltComponent>([&](world::EntityId /*Entity*/, const SpellBoltComponent& /*Bolt*/) {
        ++State.Bolts;
    });
    World.Each<FilmLoopComponent>([&](world::EntityId /*Entity*/, const FilmLoopComponent& Film) {
        State.TimeSec = Film.AgeSec;
    });
    return State;
}

}  // namespace

TEST_CASE(
    "Magic showcase: the bolt breaks the statue and the film starts over until Escape ends it",
    "[showcase][game_project]"
) {
    const test::ScopedConsoleSilence Silence;
    ShowcaseModule Module;
    const runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-magic-showcase", "game://scenes/magic.scene.json");
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    test::StepJoinTick(Engine);

    const auto RunUntil = [&](f32 FilmSec) {
        while (ReadFilm(Engine.GetWorld()).TimeSec < FilmSec) {
            REQUIRE(Engine.StepFrame());
        }
        return ReadFilm(Engine.GetWorld());
    };
    const FilmState Whole = RunUntil(4.0f);
    CHECK(Whole.LoosePieces == 0u);
    CHECK(Whole.Bolts == 0u);
    CHECK(RunUntil(4.8f).Bolts == 1u);
    const FilmState Broken = RunUntil(7.0f);
    CHECK(Broken.Bolts == 0u);
    CHECK(Broken.HeldPieces == 0u);
    CHECK(Broken.LoosePieces == Whole.HeldPieces);

    REQUIRE(RunUntil(11.6f).TimeSec >= 11.6f);
    REQUIRE(Engine.StepFrames(10) == 10u);
    const FilmState Again = ReadFilm(Engine.GetWorld());
    CHECK(Again.TimeSec < 1.0f);
    CHECK(Again.HeldPieces == Whole.HeldPieces);

    CHECK_FALSE(Engine.GetPlatform().ShouldQuit());
    platform::InputFrame Escape{};
    Escape.SetKeyDown(platform::KeyCode::Escape, true);
    Engine.GetPlatform().InjectInput(Escape);
    Engine.StepFrames(3);
    CHECK(Engine.GetPlatform().ShouldQuit());
}
