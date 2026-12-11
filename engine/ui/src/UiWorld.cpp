#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

#include "UiSystems.h"
#include "UiText.h"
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
    explicit Impl(UiWorldConfig Config)
        : Text(std::move(Config.ReadFile), Config.GlyphAtlasSizePixels) {}

    world::World Entities;
    UiScheduler Systems;
    UiLayoutService Layout;
    UiTextService Text;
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

UiWorld::UiWorld(UiWorldConfig Config)
    : Self(std::make_unique<Impl>(std::move(Config))) {}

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
    const bool Reload = Path == Self->ScreenPath;
    const core::Result<void> Loaded = Reload
        ? world::SceneSerializer::HotReloadFromJson(Self->Entities, AsScene, &Self->ScreenJson)
        : world::SceneSerializer::FromJson(Self->Entities, AsScene);
    if (!Loaded) {
        return core::Fail(Loaded.error().Code, std::format("screen '{}': {}", Path, Loaded.error().Message));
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

UiGlyphAtlasInfo UiWorld::GetGlyphAtlas() const noexcept {
    return Self->Text.GetAtlas();
}

void UiWorld::SetGlyphAtlasTexture(u32 BindlessTextureIndex) noexcept {
    Self->Text.SetAtlasTexture(BindlessTextureIndex);
}

core::Json UiWorld::Inspect() const {
    core::Json Result = core::Json::MakeObject();
    Result["entities"] = static_cast<u64>(Self->Entities.GetAliveEntityCount());
    Result["layout_nodes"] = static_cast<u64>(Self->Layout.GetNodeCount());
    Result["fonts"] = static_cast<u64>(Self->Text.GetFontCount());
    Result["atlas_glyphs"] = static_cast<u64>(Self->Text.GetAtlasGlyphCount());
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

core::Result<UiStringTable> UiStringTable::FromJson(const core::Json& Table) {
    if (!Table.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "a string table is one object of keys and strings");
    }
    UiStringTable Out;
    for (const auto& [Key, Value] : Table.Members()) {
        const std::string* Text = Value.AsString();
        if (Text == nullptr) {
            return core::Fail(core::ErrorCode::InvalidData, std::format("string table key '{}': not a string", Key));
        }
        Out.Strings.emplace(Key, *Text);
    }
    return Out;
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
    RegisterScreenComponent.operator()<TextComponent>();
    RegisterScreenComponent.operator()<TextFontComponent>();
    RegisterScreenComponent.operator()<TextColorComponent>();
    RegisterScreenComponent.operator()<TextLayoutComponent>();
    (void)Entities.RegisterComponent<TextRuntimeComponent>();
    ScreenComponents.insert(world::ChildOfComponent::DescribeType().Name);
    ScreenComponents.insert(world::VisibilityComponent::DescribeType().Name);
    (void)Entities.SetResource(UiTime{});
    (void)Entities.SetResource(UiViewport{});
    (void)Entities.SetResource(UiScale{});
    (void)Entities.SetResource(UiSafeArea{});
    (void)Entities.SetResource(UiDrawOutput{});
    (void)Entities.SetResource(UiStringTable{});
    Entities.SetService(Ui.Self->Layout);
    Entities.SetService(Ui.Self->Text);

    UiScheduler& Systems = Ui.GetSystems();
    if (core::Result<void> Added = AddTextSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddLayoutSystems(Systems); !Added) {
        return Added;
    }
    if (core::Result<void> Added = AddStackSystems(Systems); !Added) {
        return Added;
    }
    return Systems.Build();
}

}  // namespace plana::ui
