#include "plana/gameplay/UiAction.h"

#include <algorithm>
#include <format>
#include <string>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/UnknownName.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& UiActionRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UiActionRequest>("A UI button asks the game for an action")
            .Field("Action", &UiActionRequest::Action)
            .Describe("A name the game registered")
            .Field("Input", &UiActionRequest::Input)
            .Describe("Slider value, Checkbox 1 or 0, Dropdown option index, or TextInput 1 when its editing ends")
            .Field("Text", &UiActionRequest::Text)
            .Describe("A TextInput's text")
            .Field("Item", &UiActionRequest::Item)
            .Describe("The UiList item index of the row the control is in, if it is in a list row")
            .Field("List", &UiActionRequest::List)
            .Describe("The name of that UiList's entity")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& UiActionMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UiActionMessage>("A UI button asked the game for an action this tick")
            .Field("Action", &UiActionMessage::Action)
            .Describe("A name the game registered")
            .Field("Input", &UiActionMessage::Input)
            .Describe("Slider value, Checkbox 1 or 0, Dropdown option index, or TextInput 1 when its editing ends")
            .Field("Text", &UiActionMessage::Text)
            .Describe("A TextInput's text")
            .Field("Item", &UiActionMessage::Item)
            .Describe("The UiList item index of the row the control is in, if it is in a list row")
            .Field("List", &UiActionMessage::List)
            .Describe("The name of that UiList's entity")
            .Build();
    return Descriptor;
}

bool UiActionNames::Has(core::StringId Name) const {
    return std::ranges::binary_search(Names, Name);
}

void RegisterUiActionTypes(world::World& TargetWorld) {
    TargetWorld.RegisterRequest<UiActionRequest>();
    TargetWorld.RegisterMessage<UiActionMessage>();
    TargetWorld.SetResource(UiActionNames{});
}

core::Result<void> AddUiActionName(world::World& TargetWorld, std::string_view Name) {
    if (Name.empty() || Name.find_first_of(" \t\n") != std::string_view::npos) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("UI action name '{}' is empty or has spaces (\"memo.close\")", Name)
        );
    }
    auto* const Actions = TargetWorld.TryGetResource<UiActionNames>();
    if (Actions == nullptr) {
        return core::Fail(core::ErrorCode::Refused, "the World has no UiActionNames (RegisterUiActionTypes)");
    }
    const core::StringId Id = core::StringId::FromText(Name);
    if (!Actions->Has(Id)) {
        Actions->Names.insert(std::ranges::upper_bound(Actions->Names, Id), Id);
    }
    return {};
}

namespace {

using UiActionWorld = world::SystemWorld<
    world::Reads<UiActionNames>,
    world::Writes<UiActionMessage>,
    world::Sends<>,
    world::Takes<UiActionRequest>>;

void WarnUnknownAction(const UiActionNames& Actions, core::StringId Action) {
    std::vector<std::string_view> Known;
    Known.reserve(Actions.Names.size());
    for (const core::StringId Name : Actions.Names) {
        Known.push_back(Name.GetText());
    }
    PLANA_LOG_WARN("UiActionRequest: {}", core::DescribeUnknownName("UI action", Action.GetText(), Known));
}

void RelayUiActions(UiActionWorld& World) {
    for (const UiActionRequest& Request : World.TakeRequests<UiActionRequest>()) {
        if (const auto& Actions = World.GetResource<UiActionNames>(); !Actions.Has(Request.Action)) {
            WarnUnknownAction(Actions, Request.Action);
        }
        World.WriteMessage(
            UiActionMessage{
                .Action = Request.Action,
                .Input = Request.Input,
                .Text = Request.Text,
                .Item = Request.Item,
                .List = Request.List,
            }
        );
    }
}

}  // namespace

core::Result<void> AddUiActionSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "gameplay.ui_actions",
             .Stage = world::SystemStage::Input,
             .InPause = world::WhilePaused::RunsInGamePause},
            &RelayUiActions
        )
    );
}

}  // namespace plana::gameplay
