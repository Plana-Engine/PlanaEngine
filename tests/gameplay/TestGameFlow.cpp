// A small game that pauses, saves and changes scenes: what runs when it enters, pauses and leaves a state, how a game
// learns what happened to its save slots, and which game resources outlive a scene.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/AssetPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

enum class RoundState : u8 {
    Title,
    Playing,
    Over,
};
enum class RoundPause : u8 {
    Paused,
    Settings,
};

struct FlowEventsResource {
    static constexpr std::string_view ResourceName = "FlowEvents";
    static constexpr bool KeepsAcrossScenes = true;
    std::string Text;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<FlowEventsResource>("Test game resource: states entered (+) and left (-), in order.")
                .Field("Text", &FlowEventsResource::Text)
                .Build();
        return Descriptor;
    }
};

struct SlotEventsResource {
    static constexpr std::string_view ResourceName = "SlotEvents";
    static constexpr bool KeepsAcrossScenes = true;
    std::string Text;
    u32 SlotCount = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SlotEventsResource>("Test game resource: the answers about save slots the game read.")
                .Field("Text", &SlotEventsResource::Text)
                .Field("SlotCount", &SlotEventsResource::SlotCount)
                .Build();
        return Descriptor;
    }
};

struct RoundScoreResource {
    static constexpr std::string_view ResourceName = "RoundScore";
    u32 Points = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<RoundScoreResource>("Test game resource: a score that ends with its scene.")
                .Field("Points", &RoundScoreResource::Points)
                .Build();
        return Descriptor;
    }
};

using FlowWorld = gameplay::GameWorld<world::Reads<gameplay::SaveSlotResultMessage>, world::Writes<FlowEventsResource>>;
using SlotWorld = gameplay::GameWorld<
    world::Reads<gameplay::SaveSlotResultMessage, gameplay::SaveSlotsResource>,
    world::Writes<SlotEventsResource>>;

template <auto State>
void NoteEnter(FlowWorld& World) {
    std::string& Text = World.GetResource<FlowEventsResource>().Text;
    Text += std::format("+{}", core::EnumName(State));
    for (const gameplay::SaveSlotResultMessage& Result : World.ReadMessages<gameplay::SaveSlotResultMessage>()) {
        if (Result.Operation == gameplay::SaveSlotOperation::Load && Result.Succeeded()) {
            Text += "(loaded)";
        }
    }
}

template <auto State>
void NoteExit(FlowWorld& World) {
    World.GetResource<FlowEventsResource>().Text += std::format("-{}", core::EnumName(State));
}

void NoteSlots(SlotWorld& World) {
    auto& Log = World.GetResource<SlotEventsResource>();
    for (const gameplay::SaveSlotResultMessage& Result : World.ReadMessages<gameplay::SaveSlotResultMessage>()) {
        Log.Text += std::format(
            "{} {} {};",
            core::EnumName(Result.Operation),
            Result.Slot.GetText(),
            Result.Succeeded() ? "ok" : "failed"
        );
    }
    Log.SlotCount = static_cast<u32>(World.GetResource<gameplay::SaveSlotsResource>().Slots.size());
}

class RoundGameModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "round_game";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(RoundState::Title);
        Components.RegisterPauseState<RoundPause>();
        Components.RegisterStateScreen(RoundState::Title, core::UiScreenPath("game://ui/title.ui.json"));
        Components.RegisterStateScreen(RoundState::Playing, core::UiScreenPath("game://ui/hud.ui.json"));
        Components.RegisterStateScreen(RoundState::Over, core::UiScreenPath("game://ui/hud.ui.json"));
        Components.RegisterStateScreen(RoundPause::Paused, core::UiScreenPath("game://ui/menu.ui.json"));
        Components.RegisterGameResource<FlowEventsResource>();
        Components.RegisterGameResource<SlotEventsResource>();
        Components.RegisterGameResource<RoundScoreResource>();
    }

    void OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) override {
        Systems.AddOnEnter(RoundState::Title, {.Name = "round_game.enter_title"}, NoteEnter<RoundState::Title>);
        Systems.AddOnEnter(RoundState::Playing, {.Name = "round_game.enter_playing"}, NoteEnter<RoundState::Playing>);
        Systems.AddOnEnter(RoundPause::Paused, {.Name = "round_game.enter_paused"}, NoteEnter<RoundPause::Paused>);
        Systems
            .AddOnEnter(RoundPause::Settings, {.Name = "round_game.enter_settings"}, NoteEnter<RoundPause::Settings>);
        Systems.AddOnExit(RoundPause::Paused, {.Name = "round_game.exit_paused"}, NoteExit<RoundPause::Paused>);
        Systems.AddOnExit(RoundPause::Settings, {.Name = "round_game.exit_settings"}, NoteExit<RoundPause::Settings>);
        Systems.AddOnExit(RoundState::Title, {.Name = "round_game.exit_title"}, NoteExit<RoundState::Title>);
        Systems.AddOnExit(RoundState::Playing, {.Name = "round_game.exit_playing"}, NoteExit<RoundState::Playing>);
        Systems.Add({.Name = "round_game.note_slots", .Stage = world::SystemStage::PrePhysics}, NoteSlots);
    }
};

constexpr std::string_view RoundScenePath = "game://scenes/round.scene.json";
constexpr std::string_view RoundScene = R"({
  "schema_version": 5,
  "scene_name": "round",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "GameStart", "components": {"GameStart": {}}}
  ]
})";

struct RoundSession {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory GameRoot{"plana_round_game"};
    test::ScopedTemporaryDirectory Saves{"plana_round_saves"};
    RoundGameModule Module;
    runtime::Runtime Engine;

    explicit RoundSession(std::string_view Name) {
        std::filesystem::create_directories(GameRoot.Path / "scenes");
        std::ofstream(GameRoot.Path / "scenes" / "round.scene.json", std::ios::binary) << RoundScene;
        std::filesystem::create_directories(GameRoot.Path / "ui");
        for (const std::string_view Screen : {"title", "hud", "menu"}) {
            std::ofstream(GameRoot.Path / "ui" / std::format("{}.ui.json", Screen), std::ios::binary)
                << std::format(R"({{"schema_version": 5, "screen": "{}", "entities": []}})", Screen);
        }
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name);
        Config.InitialScenePath = RoundScenePath;
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.SaveDirectory = Saves.Path.string();
        Config.DeterministicClock = true;
        const core::Result<void> Initialized = Engine.Initialize(Config, &Module);
        INFO((Initialized ? std::string{} : Initialized.error().Message));
        REQUIRE(Initialized);
        REQUIRE(Engine.StepFrame());
    }

    [[nodiscard]] world::World& World() {
        return Engine.GetWorld();
    }

    template <typename ResourceType>
    [[nodiscard]] ResourceType& Get() {
        auto* const Found = World().TryGetResource<ResourceType>();
        REQUIRE(Found != nullptr);
        return *Found;
    }

    [[nodiscard]] std::vector<std::string> OpenScreens() {
        return Engine.TryGetUi()->GetOpenScreens();
    }

    [[nodiscard]] std::string TakeFlowEvents() {
        return std::exchange(Get<FlowEventsResource>().Text, {});
    }
    [[nodiscard]] std::string TakeSlotEvents() {
        return std::exchange(Get<SlotEventsResource>().Text, {});
    }

    // As a tool sends it, so that a recording repeats it.
    void Send(std::string_view Request, const core::Json& Fields) {
        REQUIRE(Engine.SendRecordedRequest(Request, Fields));
    }

    void GoTo(RoundState Next) {
        Send("GameStateChangeRequest", {{"next", core::EnumName(Next)}});
        REQUIRE(Engine.StepFrame());
    }

    void Pause(RoundPause Next) {
        Send("GamePauseRequest", {{"next", core::EnumName(Next)}});
        REQUIRE(Engine.StepFrame());
    }

    void Resume() {
        Send("GamePauseRequest", core::Json::MakeObject());
        REQUIRE(Engine.StepFrame());
    }

    void Replay(const core::Json& Recording) {
        REQUIRE(Engine.StartReplay(Recording, -1.0));
        for (u32 Frame = 0; Frame < 200 && Engine.IsReplayActive(); ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    }

    [[nodiscard]] core::Json Record() {
        const core::Result<core::Json> Recording = Engine.BuildInputRecording();
        REQUIRE(Recording);
        return *Recording;
    }
};

}  // namespace

TEST_CASE("Pausing does not leave the state: only the pause's own OnEnter and OnExit run", "[gameplay][runtime]") {
    RoundSession Session("plana-pause-keeps-state");
    CHECK(Session.TakeFlowEvents() == "+Title");
    Session.GoTo(RoundState::Playing);
    CHECK(Session.TakeFlowEvents() == "-Title+Playing");
    const world::EntityId Enemy = Session.World().Spawn("Enemy");
    Session.World().AddOrReplace<gameplay::DespawnOnExitComponent>(Enemy).State = "Playing"_id;

    Session.Pause(RoundPause::Paused);
    CHECK(Session.Engine.IsGamePaused());
    CHECK(Session.TakeFlowEvents() == "+Paused");
    CHECK(Session.Get<gameplay::GameStateResource>().IsIn(RoundState::Playing));
    Session.Pause(RoundPause::Settings);
    CHECK(Session.TakeFlowEvents() == "-Paused+Settings");
    CHECK(Session.Get<gameplay::GameStateResource>().IsIn(RoundState::Playing));
    Session.Resume();
    CHECK_FALSE(Session.Engine.IsGamePaused());
    CHECK(Session.TakeFlowEvents() == "-Settings");
    CHECK(Session.World().IsAlive(Enemy));

    SECTION("a pause to another state leaves both") {
        Session.Pause(RoundPause::Paused);
        CHECK(Session.World().IsAlive(Enemy));
        CHECK(Session.TakeFlowEvents() == "+Paused");
        Session.GoTo(RoundState::Title);
        CHECK(Session.TakeFlowEvents() == "-Paused-Playing+Title");
        CHECK_FALSE(Session.World().IsAlive(Enemy));
    }
    SECTION("a scene loaded with the state under the pause as its next state starts that state again") {
        Session.Pause(RoundPause::Paused);
        CHECK(Session.TakeFlowEvents() == "+Paused");
        Session.Send("SceneLoadRequest", {{"next_state", "Playing"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.TakeFlowEvents() == "-Paused-Playing+Playing");
        CHECK_FALSE(Session.Engine.IsGamePaused());
    }
    SECTION("a state and a pause asked in one tick enter the state first") {
        Session.Send("GamePauseRequest", {{"next", "Settings"}});
        Session.GoTo(RoundState::Title);
        CHECK(Session.TakeFlowEvents() == "-Playing+Title+Settings");
        CHECK(Session.Engine.IsGamePaused());
    }
    SECTION("a round restarts in the state it is in") {
        Session.GoTo(RoundState::Playing);
        CHECK(Session.TakeFlowEvents() == "-Playing+Playing");
        CHECK_FALSE(Session.World().IsAlive(Enemy));
    }
}

TEST_CASE("The screen of a state or pause is open exactly while the game is in it", "[gameplay][runtime][ui]") {
    using Screens = std::vector<std::string>;
    constexpr const char* Title = "game://ui/title.ui.json";
    constexpr const char* Hud = "game://ui/hud.ui.json";
    constexpr const char* Menu = "game://ui/menu.ui.json";
    RoundSession Session("plana-state-screens");
    CHECK(Session.OpenScreens() == Screens{Title});
    Session.GoTo(RoundState::Playing);
    CHECK(Session.OpenScreens() == Screens{Hud});

    SECTION("a pause opens its own over the state's") {
        Session.Pause(RoundPause::Paused);
        CHECK(Session.OpenScreens() == Screens{Hud, Menu});
        Session.Pause(RoundPause::Settings);
        CHECK(Session.OpenScreens() == Screens{Hud});
        Session.Pause(RoundPause::Paused);
        Session.Resume();
        CHECK(Session.OpenScreens() == Screens{Hud});
        Session.Pause(RoundPause::Paused);
        Session.GoTo(RoundState::Title);
        CHECK(Session.OpenScreens() == Screens{Title});
    }
    SECTION("a state with the same screen keeps it, and a restart opens it once") {
        Session.GoTo(RoundState::Over);
        CHECK(Session.OpenScreens() == Screens{Hud});
        Session.GoTo(RoundState::Over);
        CHECK(Session.OpenScreens() == Screens{Hud});
        Session.GoTo(RoundState::Title);
        CHECK(Session.OpenScreens() == Screens{Title});
    }
    SECTION("a scene loaded with a next state") {
        Session.Send("SceneLoadRequest", {{"next_state", "Title"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.OpenScreens() == Screens{Title});
    }
    CHECK(Session.Get<gameplay::GameStateResource>().Screens.size() == 4u);
}

TEST_CASE("A replay and a rebuilt world start in the pause the game was in", "[gameplay][runtime][replay]") {
    RoundSession Session("plana-pause-replay");
    Session.GoTo(RoundState::Playing);
    Session.Pause(RoundPause::Paused);
    SECTION("recorded from the pause on") {
        Session.Send("SceneLoadRequest", core::Json::MakeObject());
        REQUIRE(Session.Engine.StepFrames(3) == 3u);
    }
    SECTION("the world rebuilt in the pause") {
        REQUIRE(Session.Engine.RebuildWorld());
        REQUIRE(Session.Engine.StepFrame());
    }
    REQUIRE(Session.Engine.IsGamePaused());
    const std::string Before = Session.Get<FlowEventsResource>().Text;
    Session.Resume();
    CHECK(Session.Get<FlowEventsResource>().Text == Before + "-Paused");
    const core::Json Recording = Session.Record();
    CHECK(Recording["start_game_pause"] == "Paused");
    Session.GoTo(RoundState::Title);
    Session.Replay(Recording);
    CHECK(Session.Get<FlowEventsResource>().Text == Before + "-Paused");
}

TEST_CASE("The game learns which save slots there are and how each request went", "[gameplay][runtime]") {
    RoundSession Session("plana-save-slots");
    const auto& Slots = Session.Get<gameplay::SaveSlotsResource>();
    CHECK(Slots.Slots.empty());

    const u64 LogStart = Session.Engine.GetLogHistory().GetLastSequence();
    Session.Send("LoadGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    CHECK(Session.TakeSlotEvents() == "Load run failed;");
    CHECK(Session.Engine.GetLogHistory().Read(LogStart, core::LogLevel::Warn, 8).Entries.empty());

    Session.GoTo(RoundState::Playing);
    Session.Get<RoundScoreResource>().Points = 7;
    Session.Send("SaveGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    CHECK(Session.TakeSlotEvents() == "Save run ok;");
    const gameplay::SaveSlotItem* const Run = Slots.Find("run"_id);
    REQUIRE(Run != nullptr);
    CHECK(Run->WrittenUnixSec > 1'700'000'000);
    CHECK(Slots.Find("other"_id) == nullptr);
    CHECK(Session.Get<SlotEventsResource>().SlotCount == 1u);

    SECTION("saved as the game leaves for another scene") {
        Session.Send("SaveGameRequest", {{"slot", "second"}});
        Session.Send("SceneLoadRequest", {{"next_state", "Title"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.TakeSlotEvents() == "Save second ok;");
        CHECK(Session.Get<SlotEventsResource>().SlotCount == 2u);
    }
    SECTION("loaded: the state starts again and its OnEnter sees that a save was loaded") {
        Session.Get<FlowEventsResource>().Text.clear();
        Session.Send("SaveGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrame());
        Session.Get<RoundScoreResource>().Points = 0;
        Session.Send("LoadGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.TakeFlowEvents() == "-Playing+Playing(loaded)");
        CHECK(Session.Get<RoundScoreResource>().Points == 7u);
    }
    SECTION("saved and loaded in one tick: the load wins and the save is answered as failed") {
        Session.Get<RoundScoreResource>().Points = 0;
        Session.Send("SaveGameRequest", {{"slot", "run"}});
        Session.Send("LoadGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.Get<RoundScoreResource>().Points == 7u);
        CHECK(Session.Get<SlotEventsResource>().Text.contains("Save run failed;Load run ok;"));
    }
    SECTION("saved in the pause menu: the save holds the game under the menu") {
        Session.Pause(RoundPause::Paused);
        Session.Send("SaveGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrame());
        Session.Get<FlowEventsResource>().Text.clear();
        Session.Send("LoadGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK_FALSE(Session.Engine.IsGamePaused());
        CHECK(Session.Get<gameplay::GameStateResource>().IsIn(RoundState::Playing));
    }
    SECTION("deleted, once") {
        Session.Send("DeleteSaveRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.TakeSlotEvents() == "Delete run ok;");
        CHECK(Slots.Slots.empty());
        CHECK_FALSE(std::filesystem::exists(Session.Saves.Path / "run.save.json"));
        Session.Send("DeleteSaveRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrames(2) == 2u);
        CHECK(Session.TakeSlotEvents() == "Delete run failed;");
    }
}

TEST_CASE("The save slots are known from the first tick; other files are no slots", "[gameplay][runtime]") {
    RoundSession Session("plana-save-slots-first");
    Session.Send("SaveGameRequest", {{"slot", "b"}});
    REQUIRE(Session.Engine.StepFrame());
    std::ofstream(Session.Saves.Path / "a.save.json") << "broken";
    std::ofstream(Session.Saves.Path / "Not A Slot.save.json") << "{}";
    std::ofstream(Session.Saves.Path / "settings.json") << "{}";
    REQUIRE(Session.Engine.RebuildWorld());
    const auto& Slots = Session.Get<gameplay::SaveSlotsResource>().Slots;
    REQUIRE(Slots.size() == 2u);
    CHECK(Slots[0].Slot == "a"_id);
    CHECK(Slots[1].Slot == "b"_id);
}

TEST_CASE("A replay repeats the recorded answers and leaves the player's save files alone", "[gameplay][replay]") {
    RoundSession Session("plana-save-replay");
    Session.Send("LoadGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    Session.Send("SaveGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    Session.Send("DeleteSaveRequest", {{"slot", "run"}});
    Session.Send("SaveGameRequest", {{"slot", "kept"}});
    REQUIRE(Session.Engine.StepFrames(3) == 3u);
    const std::string Answers = Session.Get<SlotEventsResource>().Text;
    CHECK(Answers == "Load run failed;Save run ok;Delete run ok;Save kept ok;");
    const core::Json Recording = Session.Record();

    std::ofstream(Session.Saves.Path / "run.save.json", std::ios::trunc) << "newer";
    std::filesystem::remove(Session.Saves.Path / "kept.save.json");
    Session.Replay(Recording);
    CHECK(Session.Get<SlotEventsResource>().Text == Answers);
    CHECK(std::filesystem::exists(Session.Saves.Path / "run.save.json"));
    CHECK(std::filesystem::file_size(Session.Saves.Path / "run.save.json") == 5u);
    CHECK_FALSE(std::filesystem::exists(Session.Saves.Path / "kept.save.json"));
    CHECK(Session.Get<gameplay::SaveSlotsResource>().Find("kept"_id) != nullptr);
    Session.Replay(Session.Record());

    Session.Engine.SetSimulationPaused(false);
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    CHECK(Session.Get<gameplay::SaveSlotsResource>().Find("kept"_id) == nullptr);
    CHECK(Session.Get<gameplay::SaveSlotsResource>().Find("run"_id) != nullptr);
    Session.Replay(Session.Record());
}

TEST_CASE("A rewind to the moment of a save still answers it", "[gameplay][replay]") {
    RoundSession Session("plana-save-rewind");
    REQUIRE(Session.Engine.StepFrames(5) == 5u);
    Session.Send("SaveGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrame());
    const f64 SavedAtSec = Session.Engine.GetRewindTimeline().CurrentSec;
    REQUIRE(Session.Engine.StepFrames(20) == 20u);
    std::filesystem::remove(Session.Saves.Path / "run.save.json");
    REQUIRE(Session.Engine.RewindTo(SavedAtSec));
    for (u32 Frame = 0; Frame < 200 && Session.Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Session.Engine.StepFrame());
    }
    CHECK(Session.Get<SlotEventsResource>().Text.empty());
    Session.Engine.SetSimulationPaused(false);
    REQUIRE(Session.Engine.StepFrames(2) == 2u);
    CHECK(Session.Get<SlotEventsResource>().Text == "Save run ok;");
    CHECK(Session.Get<gameplay::SaveSlotsResource>().Slots.empty());
    CHECK_FALSE(std::filesystem::exists(Session.Saves.Path / "run.save.json"));
}

TEST_CASE("A game resource that keeps across scenes ends only with the play", "[gameplay][runtime][replay]") {
    RoundSession Session("plana-kept-resource");
    Session.Get<FlowEventsResource>().Text = "best";
    Session.Get<RoundScoreResource>().Points = 5;
    Session.Send("SaveGameRequest", {{"slot", "run"}});
    REQUIRE(Session.Engine.StepFrame());
    Session.Get<FlowEventsResource>().Text = "better";
    Session.Send("SceneLoadRequest", core::Json::MakeObject());
    REQUIRE(Session.Engine.StepFrame());
    CHECK(Session.Get<FlowEventsResource>().Text == "better");
    CHECK(Session.Get<RoundScoreResource>().Points == 0u);

    SECTION("a replay of the second scene starts with it") {
        REQUIRE(Session.Engine.StepFrames(3) == 3u);
        const core::Json Recording = Session.Record();
        CHECK(Recording["start_kept_resources"]["FlowEvents"]["text"] == "better");
        CHECK_FALSE(Recording["start_kept_resources"].Contains("RoundScore"));
        Session.Get<FlowEventsResource>().Text = "changed later";
        Session.Replay(Recording);
        CHECK(Session.Get<FlowEventsResource>().Text == "better");
    }
    SECTION("Stop resets it") {
        REQUIRE(Session.Engine.StopPlay());
        CHECK(Session.Get<FlowEventsResource>().Text.empty());
    }
    SECTION("a scene opened by a tool resets it") {
        REQUIRE(Session.Engine.LoadScene(RoundScenePath));
        CHECK(Session.Get<FlowEventsResource>().Text.empty());
    }
    SECTION("a loaded save brings back the saved value") {
        Session.Send("LoadGameRequest", {{"slot", "run"}});
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Session.Get<FlowEventsResource>().Text == "best");
    }
    SECTION("a rebuilt world has it") {
        REQUIRE(Session.Engine.RebuildWorld());
        CHECK(Session.Get<FlowEventsResource>().Text == "better");
    }
}
