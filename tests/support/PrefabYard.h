#pragma once

#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameModule.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::test {

// A game folder with a yard scene: a Post, and two instances of a lamp prefab, whose Lamp root has a Bulb part. The
// person edits it without graphics; Reopen is the next start of the Editor on the same files.
class PrefabYard {
public:
    static constexpr const char* PostUuid = "018f3a10-0000-4000-8000-0000000000e1";
    static constexpr const char* FirstLampUuid = "018f3a10-0000-4000-8000-0000000000e2";
    static constexpr const char* SecondLampUuid = "018f3a10-0000-4000-8000-0000000000e3";
    static constexpr std::string_view YardPath = "game://scenes/yard.scene.json";
    static constexpr std::string_view LampPath = "game://prefabs/lamp.prefab.json";

    PrefabYard() {
        std::filesystem::create_directories(GameRoot.Path / "scenes");
        std::filesystem::create_directories(GameRoot.Path / "prefabs");
        Write(LampPath, MakeLamp());
        Write(YardPath, MakeYard());
    }
    ~PrefabYard() {
        Close();
    }
    PrefabYard(const PrefabYard&) = delete;
    PrefabYard& operator=(const PrefabYard&) = delete;

    [[nodiscard]] static core::Json MakeLamp(bool WithBulb = true) {
        constexpr const char* RootUuid = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
        constexpr const char* BulbUuid = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";
        core::Json Entities = core::Json::MakeArray({
            {{"uuid", RootUuid},
             {"name", "Lamp"},
             {"components",
              {{"Transform", core::Json::MakeObject()}, {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}},
        });
        if (WithBulb) {
            Entities.PushBack({
                {"uuid", BulbUuid},
                {"name", "Bulb"},
                {"components", {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", RootUuid}}}}},
            });
        }
        return {{"schema_version", 5}, {"entities", std::move(Entities)}};
    }
    [[nodiscard]] static core::Json MakeYard() {
        const auto Lamp = [](const char* Uuid, f64 X) {
            return core::Json{
                {"uuid", Uuid},
                {"name", "Lamp"},
                {"components",
                 {{"Transform", {{"position", {X, 0.0, 0.0}}}}, {"Prefab", {{"path", std::string(LampPath)}}}}},
            };
        };
        return {
            {"schema_version", 5},
            {"scene_name", "yard"},
            {"entities",
             {{{"uuid", PostUuid}, {"name", "Post"}, {"components", {{"Transform", core::Json::MakeObject()}}}},
              Lamp(FirstLampUuid, 2.0),
              Lamp(SecondLampUuid, 4.0)}},
        };
    }

    // Starts the engine on the game folder and opens the yard.
    [[nodiscard]] core::Result<void> Open(
        runtime::RuntimeConfig Config = MakeHeadlessConfig("plana-prefab-yard"),
        gameplay::IGameModule* GameModule = nullptr
    ) {
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Run = std::make_unique<EngineRun>();
        if (core::Result<void> Started = Run->Engine.Initialize(Config, GameModule); !Started) {
            return Started;
        }
        Run->Engine.SetSimulationPaused(true);
        return Run->Engine.LoadScene(YardPath);
    }
    void Close() {
        if (Run != nullptr) {
            Run->Engine.Shutdown();
            Run.reset();
        }
    }
    [[nodiscard]] core::Result<void> Reopen() {
        Close();
        return Open();
    }

    [[nodiscard]] runtime::Runtime& GetEngine() {
        return Run->Engine;
    }
    [[nodiscard]] agent::EditorCommandRegistry& GetCommands() {
        return Run->Commands;
    }
    [[nodiscard]] const world::World& GetWorld() const {
        return Run->Engine.GetWorld();
    }

    [[nodiscard]] core::Result<core::Json> Try(std::string_view Command, const core::Json& Params) {
        return Run->Commands.Invoke(Command, Params, agent::EditSource::Person());
    }
    core::Json Do(std::string_view Command, const core::Json& Params = core::Json::MakeObject()) {
        return ValueOf(Try(Command, Params));
    }
    // Runs a command that makes an entity and gives its uuid: the root's when it makes several.
    [[nodiscard]] std::string Make(std::string_view Command, const core::Json& Params) {
        const core::Json Made = Do(Command, Params);
        const core::Json* const All = Made.Find("entity_uuids");
        return All != nullptr ? *(*All)[0u].AsString() : Made.StringOr("uuid");
    }
    // For a step that may refuse: what it answered is told only when a check after it fails.
    void Attempt(std::string_view Command, const core::Json& Params = core::Json::MakeObject()) {
        const core::Result<core::Json> Answer = Try(Command, Params);
        UNSCOPED_INFO(Command << ": " << (Answer ? "accepted" : Answer.error().Message));
    }
    void MoveTo(std::string_view UuidText, f64 X) {
        Do("entity_patch", {{"uuid", UuidText}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}});
    }
    // Lets the game run for some frames and leaves it playing.
    void Play(u64 Frames = 3) {
        Run->Engine.SetSimulationPaused(false);
        Run->Engine.StepFrames(Frames);
    }
    [[nodiscard]] bool HasEdits() {
        return !GetEngine().GetSceneEdits().IsEmpty();
    }
    [[nodiscard]] bool HasEntity(std::string_view Uuid) const {
        return GetWorld().IsAlive(Find(Uuid));
    }
    core::Json Undo() {
        return Do("edit_undo");
    }
    void PlayAndPause(u64 Frames) {
        Play(Frames);
        GetEngine().SetSimulationPaused(true);
    }
    void RewindTo(f64 TimeSec) {
        const core::Result<core::Json> Started = GetEngine().RewindTo(TimeSec);
        INFO(WhyFailed(Started));
        REQUIRE(Started.has_value());
        for (u32 Frame = 0; Frame < 200 && GetEngine().IsReplayActive(); ++Frame) {
            REQUIRE(GetEngine().StepFrame());
        }
    }
    void MoveAsAgent(std::string_view Uuid, f64 X) {
        const core::Json Params{{"uuid", Uuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}};
        REQUIRE(GetCommands().Invoke("entity_patch", Params, agent::EditSource::Agent("ai")));
    }

    [[nodiscard]] world::EntityId Find(std::string_view UuidText) const {
        return GetWorld().FindEntityByUuid(ValueOf(core::Uuid::Parse(UuidText)));
    }
    [[nodiscard]] f64 GetX(std::string_view UuidText) const {
        return GetWorld().Get<world::TransformComponent>(Find(UuidText)).Position.X;
    }
    // The part of that name under the lamp; empty when the lamp has none.
    [[nodiscard]] std::vector<std::string> ListChildrenNamed(std::string_view ParentUuid, std::string_view Name) const {
        const core::Uuid Parent = ValueOf(core::Uuid::Parse(ParentUuid));
        std::vector<std::string> Found;
        GetWorld().Each<world::ChildOfComponent>([&](world::EntityId Entity, const world::ChildOfComponent& ChildOf) {
            const auto* const Label = GetWorld().TryGet<world::NameComponent>(Entity);
            if (ChildOf.Parent.Id == Parent && Label != nullptr && Label->Name == Name) {
                Found.push_back(GetWorld().GetUuid(Entity).ToString());
            }
        });
        std::ranges::sort(Found);
        return Found;
    }
    [[nodiscard]] usize CountBulbs(std::string_view LampUuid) const {
        return ListChildrenNamed(LampUuid, "Bulb").size();
    }
    [[nodiscard]] std::string GetBulb(std::string_view LampUuid) const {
        const std::vector<std::string> Bulbs = ListChildrenNamed(LampUuid, "Bulb");
        return Bulbs.empty() ? std::string() : Bulbs.front();
    }

    [[nodiscard]] std::filesystem::path FileOf(std::string_view GamePath) const {
        return GameRoot.Path / GamePath.substr(std::string_view("game://").size());
    }
    void Write(std::string_view GamePath, const core::Json& Root) const {
        std::ofstream(FileOf(GamePath)) << core::ToCanonicalJsonText(Root);
    }
    [[nodiscard]] std::string ReadText(std::string_view GamePath) const {
        std::ostringstream Text;
        Text << std::ifstream(FileOf(GamePath)).rdbuf();
        return Text.str();
    }

    ScopedTemporaryDirectory GameRoot{"plana_prefab_yard"};

private:
    struct EngineRun {
        runtime::Runtime Engine;
        agent::EditorCommandRegistry Commands{Engine};
    };

    ScopedConsoleSilence ConsoleSilence;
    std::unique_ptr<EngineRun> Run;
};

}  // namespace plana::test
