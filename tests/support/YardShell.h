#pragma once

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

#include "PrefabYard.h"
#include "TestKeys.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "ViewportView.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/editor/EditorApp.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::test {

// The Editor, paused, on a prefab yard with nothing selected, with the clicks a person makes on it.
struct YardShell {
    PrefabYard Yard;
    editor::EditorSession Session;
    bool Started = false;

    explicit YardShell(
        const core::Json& Scene = PrefabYard::MakeYard(),
        gameplay::IGameModule* GameModule = nullptr,
        const std::string& PreferencesFile = {}
    ) {
        Yard.Write(PrefabYard::YardPath, Scene);
        const runtime::RuntimeConfig Config = MakeGpuSceneConfig("plana-yard-shell", {}, 1280, 720);
        Started = Yard.Open(Config, GameModule).has_value() &&
            Session.Initialize(
                Yard.GetCommands(),
                editor::EditorConfig{.StartPaused = true, .PreferencesFile = PreferencesFile}
            );
        if (Started) {
            Step(2);
            Session.SelectEntity({});
        }
    }
    ~YardShell() {
        Session.Shutdown();
    }
    YardShell(const YardShell&) = delete;
    YardShell& operator=(const YardShell&) = delete;

    void Step(u64 Frames) {
        REQUIRE(Yard.GetEngine().StepFrames(Frames) == Frames);
    }
    void Pointer(core::Vec2 At, bool Down, bool Changed, std::initializer_list<platform::KeyCode> Held = {}) {
        platform::InputFrame Frame{};
        Frame.PointerPosition = At;
        Frame.SetKeyDown(platform::KeyCode::MouseLeft, Down);
        for (const platform::KeyCode Key : Held) {
            Frame.SetKeyDown(Key, true);
        }
        if (Changed) {
            Frame.RecordKeyEvent(platform::KeyCode::MouseLeft, Down);
        }
        Yard.GetEngine().GetPlatform().InjectInput(Frame);
        Step(1);
    }
    void Click(core::Vec2 At, std::initializer_list<platform::KeyCode> Held = {}) {
        Pointer(At, true, true, Held);
        Pointer(At, false, true, Held);
        Step(1);
    }
    void Drag(core::Vec2 From, core::Vec2 To) {
        Pointer(From, true, true);
        Pointer(From + core::Vec2{0.0f, 12.0f}, true, false);
        Pointer(To, true, false);
        Pointer(To, false, true);
        Step(2);
    }

    [[nodiscard]] core::Vec2 MiddleOf(std::string_view Node) const {
        const ui::UiNodeRect Rect = ValueOf(Session.FindShellNode(Node));
        return Rect.MinPixels + (Rect.SizePixels * 0.5f);
    }
    void Press(platform::KeyCode Key, std::initializer_list<platform::KeyCode> Held = {}) {
        PressKey(Yard.GetEngine().GetPlatform(), Key, Held);
        Step(2);
    }
    // Enter in the text field being typed in.
    void Submit() {
        Yard.GetEngine().GetPlatform().InjectTextEditKey(platform::KeyCode::Enter);
        Step(2);
    }
    void Type(std::string_view Text) {
        Yard.GetEngine().GetPlatform().InjectTextInput(Text);
        Step(2);
    }
    [[nodiscard]] core::Vec2 OutlinerRow(u32 Row) const {
        const ui::UiNodeRect Rows = ValueOf(Session.FindShellNode("outliner_rows"));
        return Rows.MinPixels + core::Vec2{90.0f, (22.0f * static_cast<f32>(Row)) + 11.0f};
    }
    [[nodiscard]] core::Vec2 PixelsOf(world::EntityId Entity, const core::DVec3& OffsetM = {0.0, 0.0, 0.0}) {
        const ui::UiNodeRect Image = ValueOf(Session.FindShellNode("viewport_image"));
        const editor::ViewportView View{
            .Camera = Yard.GetEngine().TryGetRenderer()->GetRenderCamera(),
            .MinPixels = Image.MinPixels,
            .SizePixels = Image.SizePixels,
        };
        return ValueOf(View.ToPixels(PlaceOf(Entity).Translated(OffsetM)));
    }
    [[nodiscard]] core::WorldPosition64 PlaceOf(world::EntityId Entity) const {
        return Yard.GetWorld().Get<world::GlobalTransformComponent>(Entity).Position;
    }
    [[nodiscard]] usize CountEntities() const {
        usize Count = 0;
        Yard.GetWorld().Each<world::NameComponent>([&Count](world::EntityId, const world::NameComponent&) {
            ++Count;
        });
        return Count;
    }
    [[nodiscard]] bool IsSelected(std::string_view Uuid) const {
        return std::ranges::contains(Session.GetSelectedEntities(), Yard.Find(Uuid));
    }
};

}  // namespace plana::test
