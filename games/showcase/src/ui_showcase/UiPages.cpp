#include "plana/games/showcase/ui_showcase/UiPages.h"

#include <algorithm>
#include <format>
#include <span>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/UiAction.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId NextAction = "ui_showcase.next_page"_id;
constexpr core::StringId PreviousAction = "ui_showcase.previous_page"_id;
constexpr core::StringId ChooseAction = "ui_showcase.choose_page"_id;
constexpr core::StringId OpenMenuAction = "ui_showcase.open_menu"_id;
constexpr core::StringId CloseMenuAction = "ui_showcase.close_menu"_id;
constexpr core::StringId MenuKey = "menu"_id;
constexpr core::StringId NextKey = "next_page"_id;
constexpr core::StringId PreviousKey = "previous_page"_id;
constexpr std::string_view MenuScreen = "game://ui/ui_showcase/menu.ui.json";
constexpr std::string_view BarScreen = "game://ui/ui_showcase/page_bar.ui.json";

using TurnPageWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::UiActionMessage,
        gameplay::PlayerComponent,
        gameplay::PlayerInputs,
        UiPageComponent,
        world::FixedTime>,
    world::Writes<UiPagesResource, world::CameraComponent>,
    world::Sends<gameplay::OpenScreenRequest, gameplay::CloseScreenRequest>>;

struct ShownPage {
    world::EntityId Entity{};
    UiPageComponent Page;
};

std::vector<ShownPage> SortedPages(TurnPageWorld& World) {
    std::vector<ShownPage> Pages;
    World.Each<UiPageComponent>([&](world::EntityId Entity, const UiPageComponent& Page) {
        Pages.push_back(ShownPage{.Entity = Entity, .Page = Page});
    });
    std::ranges::sort(Pages, {}, [](const ShownPage& Shown) {
        return Shown.Page.Order;
    });
    return Pages;
}

void Turn(UiPagesResource& UiPages, u32 Count, u32 Steps) {
    UiPages.Page = (UiPages.Page + Steps) % Count;
    UiPages.MenuOpen = false;
}

// A menu screen keeps the keyboard to itself, so only the pages that are played take these keys.
void ApplyKeys(TurnPageWorld& World, UiPagesResource& UiPages, u32 Count) {
    const gameplay::PlayerInputs& Inputs = World.GetResource<gameplay::PlayerInputs>();
    World.Each<gameplay::PlayerComponent>([&](world::EntityId /*Entity*/, const gameplay::PlayerComponent& Player) {
        const platform::ResolvedInputActions& Input = Inputs.ForPlayer(Player);
        if (Input.WasActionPressed(MenuKey)) {
            UiPages.MenuOpen = true;
        } else if (Input.WasActionPressed(NextKey)) {
            Turn(UiPages, Count, 1);
        } else if (Input.WasActionPressed(PreviousKey)) {
            Turn(UiPages, Count, Count - 1);
        }
    });
}

void ApplyActions(TurnPageWorld& World, UiPagesResource& UiPages, u32 Count) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        if (Message.Action == NextAction) {
            Turn(UiPages, Count, 1);
        } else if (Message.Action == PreviousAction) {
            Turn(UiPages, Count, Count - 1);
        } else if (Message.Action == ChooseAction && Message.Item && *Message.Item < Count) {
            UiPages.Page = *Message.Item;
            UiPages.MenuOpen = false;
        } else if (Message.Action == OpenMenuAction) {
            UiPages.MenuOpen = true;
        } else if (Message.Action == CloseMenuAction) {
            UiPages.MenuOpen = false;
        }
    }
}

void DescribePages(UiPagesResource& UiPages, std::span<const ShownPage> Pages) {
    UiPages.PageCount = static_cast<u32>(Pages.size());
    UiPages.Pages.clear();
    for (u32 Index = 0; Index < Pages.size(); ++Index) {
        const UiPageComponent& Page = Pages[Index].Page;
        UiPages.Pages.push_back(
            UiPageItem{
                .StyleKey = std::format("style.{}", Page.Style.GetText()),
                .TitleKey = std::format("page.{}", Page.Title.GetText()),
                .Number = std::format("{:02}", Index + 1),
                .Current = Index == UiPages.Page,
            }
        );
    }
    const UiPageItem& Current = UiPages.Pages[UiPages.Page];
    UiPages.StyleKey = Current.StyleKey;
    UiPages.TitleKey = Current.TitleKey;
    UiPages.Number = Current.Number;
}

// The bar opens last so that its buttons work over a page that is a menu.
void ShowScreen(TurnPageWorld& World, UiPagesResource& UiPages, const core::UiScreenPath& Screen) {
    if (!UiPages.ShownScreen.GetPath().empty()) {
        World.SendRequest(gameplay::CloseScreenRequest{.Path = UiPages.ShownScreen});
        if (UiPages.ShownScreen != core::UiScreenPath(MenuScreen)) {
            World.SendRequest(gameplay::CloseScreenRequest{.Path = core::UiScreenPath(BarScreen)});
        }
    }
    World.SendRequest(gameplay::OpenScreenRequest{.Path = Screen});
    if (Screen != core::UiScreenPath(MenuScreen)) {
        World.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath(BarScreen)});
    }
    UiPages.ShownScreen = Screen;
    UiPages.OpenSec = 0.0f;
}

void TurnPage(TurnPageWorld& World) {
    UiPagesResource& UiPages = World.GetResource<UiPagesResource>();
    const std::vector<ShownPage> Pages = SortedPages(World);
    if (Pages.empty()) {
        return;
    }
    const auto Count = static_cast<u32>(Pages.size());
    ApplyKeys(World, UiPages, Count);
    ApplyActions(World, UiPages, Count);
    UiPages.Page = std::min(UiPages.Page, Count - 1);
    DescribePages(UiPages, Pages);
    const ShownPage& Shown = Pages[UiPages.Page];
    UiPages.Title = UiPages.MenuOpen ? core::StringId{} : Shown.Page.Title;
    for (const ShownPage& Page : Pages) {
        World.Get<world::CameraComponent>(Page.Entity).IsActive = Page.Entity == Shown.Entity;
    }
    const core::UiScreenPath Screen = UiPages.MenuOpen ? core::UiScreenPath(MenuScreen) : Shown.Page.Screen;
    if (Screen != UiPages.ShownScreen) {
        ShowScreen(World, UiPages, Screen);
    } else {
        UiPages.OpenSec += World.GetResource<world::FixedTime>().DeltaSec;
    }
}

}  // namespace

const core::TypeDescriptor& UiPageItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<UiPageItem>("UI showcase: a page in the menu")
                                                       .Field("StyleKey", &UiPageItem::StyleKey)
                                                       .Field("TitleKey", &UiPageItem::TitleKey)
                                                       .Field("Number", &UiPageItem::Number)
                                                       .Field("Current", &UiPageItem::Current)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& UiPageComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UiPageComponent>("UI showcase: opens a screen and films it from this camera")
            .Requires<world::CameraComponent>()
            .Field("Order", &UiPageComponent::Order)
            .Describe("Place in the level, from 0")
            .Field("Style", &UiPageComponent::Style)
            .Describe("The look the page is an example of: its text is the key style.<Style>")
            .Field("Title", &UiPageComponent::Title)
            .Describe("Its text is the key page.<Title>")
            .Field("Screen", &UiPageComponent::Screen)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& UiPagesResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<UiPagesResource>("UI showcase: the page shown and the list of all pages")
            .Field("Page", &UiPagesResource::Page)
            .ReadOnlyNotSaved()
            .Field("MenuOpen", &UiPagesResource::MenuOpen)
            .ReadOnlyNotSaved()
            .Field("Title", &UiPagesResource::Title)
            .Describe("The page that is open; empty while the menu is")
            .ReadOnlyNotSaved()
            .Field("OpenSec", &UiPagesResource::OpenSec)
            .Describe("Time since the open page came up")
            .ReadOnlyNotSaved()
            .Field("ShownScreen", &UiPagesResource::ShownScreen)
            .ReadOnlyNotSaved()
            .Field("StyleKey", &UiPagesResource::StyleKey)
            .ReadOnlyNotSaved()
            .Field("TitleKey", &UiPagesResource::TitleKey)
            .ReadOnlyNotSaved()
            .Field("Number", &UiPagesResource::Number)
            .ReadOnlyNotSaved()
            .Field("PageCount", &UiPagesResource::PageCount)
            .ReadOnlyNotSaved()
            .Field("Pages", &UiPagesResource::Pages)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterUiPagesComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<UiPageComponent>();
    Components.RegisterGameResource<UiPagesResource>();
    Components.RegisterUiAction(NextAction.GetText());
    Components.RegisterUiAction(PreviousAction.GetText());
    Components.RegisterUiAction(ChooseAction.GetText());
    Components.RegisterUiAction(OpenMenuAction.GetText());
    Components.RegisterUiAction(CloseMenuAction.GetText());
}

void RegisterUiPagesSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add({.Name = "showcase.turn_page", .Stage = world::SystemStage::Gameplay}, TurnPage);
}

}  // namespace plana::games::showcase
