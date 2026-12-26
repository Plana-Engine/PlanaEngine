#pragma once

#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "plana/core/Math.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::platform {

inline constexpr core::StringId DefaultInputContext = "Default"_id;

template <typename ValueType>
using InputNameMap = std::unordered_map<core::StringId, ValueType, core::StringIdHasher>;

struct InputNameCatalog {
    std::unordered_set<core::StringId, core::StringIdHasher> Actions;
    std::unordered_set<core::StringId, core::StringIdHasher> Axes;
};

struct PointerState {
    core::Vec2 Pixels{0.0f, 0.0f};
    core::WorldPosition64 RayOrigin;
    core::Vec3 RayDirection = core::Axis::Forward;
    bool OverUi = false;

    [[nodiscard]] bool operator==(const PointerState&) const = default;
};

struct ResolvedInputActions {
    static constexpr std::string_view ResourceName = "ResolvedInputActions";

    core::StringId ActiveContext = DefaultInputContext;
    bool UiOverlayActive = false;
    // False while the player is in another program or the window is minimized: a game that should wait pauses itself.
    bool WindowFocused = true;

    core::Vec2 MoveVector{0.0f, 0.0f};
    core::Vec2 LookDelta{0.0f, 0.0f};

    InputNameMap<bool> ActionDown;
    InputNameMap<bool> ActionPressed;
    InputNameMap<bool> ActionReleased;
    InputNameMap<f32> Axes;

    // Empty while the mouse is locked or outside the game's view, and for every player but the first.
    std::optional<PointerState> Pointer;

    std::shared_ptr<const InputNameCatalog> KnownNames;

    // Whether any input context of the game defines the action; the reads below take a name none defines for a typo.
    [[nodiscard]] bool HasAction(core::StringId Name) const {
        return KnownNames != nullptr && KnownNames->Actions.contains(Name);
    }

    [[nodiscard]] bool IsActionDown(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionDown.find(Name);
        return It != ActionDown.end() && It->second;
    }

    [[nodiscard]] bool WasActionPressed(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionPressed.find(Name);
        return It != ActionPressed.end() && It->second;
    }

    [[nodiscard]] bool WasActionReleased(core::StringId Name) const {
        CheckKnownAction(Name);
        const auto It = ActionReleased.find(Name);
        return It != ActionReleased.end() && It->second;
    }

    [[nodiscard]] f32 GetAxis(core::StringId Name, f32 DefaultValue = 0.0f) const {
        CheckKnownAxis(Name);
        const auto It = Axes.find(Name);
        return (It != Axes.end()) ? It->second : DefaultValue;
    }

private:
    void CheckKnownAction(core::StringId Name) const;
    void CheckKnownAxis(core::StringId Name) const;
};

}  // namespace plana::platform
