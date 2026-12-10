#include "plana/ui/UiWorld.h"

#include <algorithm>
#include <format>
#include <utility>

#include "UiSystems.h"
#include "UiText.h"
#include "plana/core/Profiler.h"
#include "plana/ui/UiComponents.h"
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
};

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
    (void)Entities.RegisterComponent<NodeComponent>();
    (void)Entities.RegisterComponent<NodeRuntimeComponent>();
    (void)Entities.RegisterComponent<BackgroundColorComponent>();
    (void)Entities.RegisterComponent<BorderColorComponent>();
    (void)Entities.RegisterComponent<ZIndexComponent>();
    (void)Entities.RegisterComponent<TextComponent>();
    (void)Entities.RegisterComponent<TextFontComponent>();
    (void)Entities.RegisterComponent<TextColorComponent>();
    (void)Entities.RegisterComponent<TextLayoutComponent>();
    (void)Entities.RegisterComponent<TextRuntimeComponent>();
    (void)Entities.SetResource(UiTime{});
    (void)Entities.SetResource(UiViewport{});
    (void)Entities.SetResource(UiScale{});
    (void)Entities.SetResource(UiSafeArea{});
    (void)Entities.SetResource(UiDrawOutput{});
    (void)Entities.SetResource(UiStringTable{});
    Entities.SetService(Ui.Self->Layout);
    Entities.SetService(Ui.Self->Text);

    UiScheduler& Systems = Ui.GetSystems();
#if !defined(NDEBUG) || defined(PLANA_ENABLE_ASSERTS)
    // Builds with asserts check every UI system's declared access, like the game World's (Runtime).
    Systems.SetAccessCheckEnabled(true);
#endif
    std::string Error;
    if (!AddTextSystems(Systems, Error) || !AddLayoutSystems(Systems, Error) || !AddStackSystems(Systems, Error) ||
        !Systems.Build(Error)) {
        return core::Fail(core::ErrorCode::Internal, std::move(Error));
    }
    return {};
}

}  // namespace plana::ui
