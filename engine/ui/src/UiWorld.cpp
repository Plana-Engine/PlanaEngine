#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

#include "UiSystems.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/SystemSchedulerImpl.h"
#include "plana/world/World.h"

namespace plana::world {
template class BasicSystemScheduler<ui::UiStage>;
}  // namespace plana::world

namespace plana::ui {

struct UiWorld::Impl {
    world::World Entities;
    UiScheduler Systems;
    UiLayoutService Layout;
    core::UiDrawList NoDrawList;
    // Components a screen file may hold: the UI's own and the hierarchy and visibility the game World shares.
    std::set<std::string, std::less<>> ScreenComponents;
    std::string ScreenPath;
    core::Json ScreenJson;
};

namespace {

// A screen file's header and that every component of every entity is one a screen may hold.
core::Result<void> CheckScreenFile(const core::Json& Screen, const std::set<std::string, std::less<>>& Allowed) {
    if (!Screen.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "a screen file is one JSON object");
    }
    const std::string* Name = Screen["screen"].AsString();
    if (Name == nullptr || Name->empty()) {
        return core::Fail(core::ErrorCode::InvalidData, R"(a screen file names its screen: "screen": "pause_menu")");
    }
    for (const std::string_view SceneOnly : {"scene_name", "required_game_module"}) {
        if (Screen.Contains(SceneOnly)) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("'{}' belongs to scenes, not screens", SceneOnly)
            );
        }
    }
    for (const core::Json& Entity : Screen["entities"].Elements()) {
        for (const auto& [Component, Fields] : Entity["components"].Members()) {
            if (!Allowed.contains(Component)) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("'{}' is not a UI component: a screen holds only UI components", Component)
                );
            }
        }
    }
    return {};
}

}  // namespace

UiWorld::UiWorld()
    : Self(std::make_unique<Impl>()) {}

UiWorld::~UiWorld() = default;

world::World& UiWorld::GetWorld() noexcept {
    return Self->Entities;
}

const world::World& UiWorld::GetWorld() const noexcept {
    return Self->Entities;
}

UiScheduler& UiWorld::GetSystems() noexcept {
    return Self->Systems;
}

bool UiWorld::Update(const UiFrameOptions& Options) {
    PLANA_PROFILE_SCOPE("UiWorld::Update");
    world::World& Entities = Self->Entities;
    if (auto* Time = Entities.TryGetResource<UiTime>(); Time != nullptr) {
        Time->DeltaSec = std::max(0.0, Options.DeltaSec);
        Time->ElapsedSec += Time->DeltaSec;
        ++Time->Frame;
    }
    if (auto* Display = Entities.TryGetResource<UiViewport>(); Display != nullptr) {
        Display->WidthPixels = Options.DisplayWidthPixels;
        Display->HeightPixels = Options.DisplayHeightPixels;
    }
    if (auto* SafeArea = Entities.TryGetResource<UiSafeArea>(); SafeArea != nullptr) {
        *SafeArea = Options.SafeArea;
    }
    if (auto* Scale = Entities.TryGetResource<UiScale>(); Scale != nullptr) {
        const f32 FitWidth = static_cast<f32>(Options.DisplayWidthPixels) / Scale->ReferenceWidthPixels;
        const f32 FitHeight = static_cast<f32>(Options.DisplayHeightPixels) / Scale->ReferenceHeightPixels;
        Scale->Factor = std::min(FitWidth, FitHeight) * Scale->UserScale;
    }

    Self->Systems.RunFrameStartSyncPoint(Entities);
    for (const UiStage Stage : world::StagesOf<UiStage>) {
        world::BasicSystemContext<UiStage> Context{.TargetWorld = &Entities, .Stage = Stage};
        if (!Self->Systems.RunStage(Stage, Context)) {
            return false;
        }
    }
    return true;
}

core::Result<void> UiWorld::LoadScreen(std::string_view Path, const core::Json& Screen) {
    if (Self->ScreenComponents.empty()) {
        return core::Fail(core::ErrorCode::Refused, "the UI world has no UI (RegisterUi)");
    }
    if (core::Result<void> Checked = CheckScreenFile(Screen, Self->ScreenComponents); !Checked) {
        return core::Fail(Checked.error().Code, std::format("screen '{}': {}", Path, Checked.error().Message));
    }
    // The scene loader reads the screen's name as the world's scene name.
    core::Json AsScene = Screen;
    AsScene["scene_name"] = Screen["screen"];
    std::string Error;
    const bool Reload = Path == Self->ScreenPath;
    const bool Loaded = Reload
        ? world::SceneSerializer::HotReloadFromJson(Self->Entities, AsScene, Error, &Self->ScreenJson)
        : world::SceneSerializer::FromJson(Self->Entities, AsScene, Error);
    if (!Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("screen '{}': {}", Path, Error));
    }
    Self->ScreenPath = std::string(Path);
    Self->ScreenJson = std::move(AsScene);
    return {};
}

const std::string& UiWorld::GetScreenPath() const noexcept {
    return Self->ScreenPath;
}

const core::UiDrawList& UiWorld::GetDrawList() const noexcept {
    const UiDrawOutput* Output = Self->Entities.TryGetResource<UiDrawOutput>();
    return Output != nullptr ? Output->DrawList : Self->NoDrawList;
}

core::Json UiWorld::Inspect() const {
    core::Json Result = core::Json::MakeObject();
    Result["entities"] = static_cast<u64>(Self->Entities.GetAliveEntityCount());
    Result["layout_nodes"] = static_cast<u64>(Self->Layout.GetNodeCount());
    if (const UiScale* Scale = Self->Entities.TryGetResource<UiScale>(); Scale != nullptr) {
        Result["scale_factor"] = Scale->Factor;
    }
    if (const UiTime* Time = Self->Entities.TryGetResource<UiTime>(); Time != nullptr) {
        Result["frame"] = Time->Frame;
    }
    Result["draw_commands"] = static_cast<u64>(GetDrawList().Commands.size());
    Result["systems"] = Self->Systems.Inspect();
    return Result;
}

core::Result<void> RegisterUi(UiWorld& Ui) {
    world::World& Entities = Ui.GetWorld();
    std::set<std::string, std::less<>>& ScreenComponents = Ui.Self->ScreenComponents;
    const auto RegisterScreenComponent = [&]<typename ComponentType>() {
        (void)Entities.RegisterComponent<ComponentType>();
        ScreenComponents.insert(ComponentType::DescribeType().Name);
    };
    RegisterScreenComponent.operator()<NodeComponent>();
    (void)Entities.RegisterComponent<NodeRuntimeComponent>();
    RegisterScreenComponent.operator()<BackgroundColorComponent>();
    RegisterScreenComponent.operator()<BorderColorComponent>();
    RegisterScreenComponent.operator()<ZIndexComponent>();
    ScreenComponents.insert(world::ChildOfComponent::DescribeType().Name);
    ScreenComponents.insert(world::VisibilityComponent::DescribeType().Name);
    (void)Entities.SetResource(UiTime{});
    (void)Entities.SetResource(UiViewport{});
    (void)Entities.SetResource(UiScale{});
    (void)Entities.SetResource(UiSafeArea{});
    (void)Entities.SetResource(UiDrawOutput{});
    Entities.SetService(Ui.Self->Layout);

    UiScheduler& Systems = Ui.GetSystems();
    std::string Error;
    if (!AddLayoutSystems(Systems, Error) || !AddStackSystems(Systems, Error) || !Systems.Build(Error)) {
        return core::Fail(core::ErrorCode::Internal, std::move(Error));
    }
    return {};
}

}  // namespace plana::ui
