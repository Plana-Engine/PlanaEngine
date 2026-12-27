// UiBind and UiList: game resource fields copied into UI fields every frame, lists with one template copy per item of
// a game array, and the checks a screen's bindings pass when it loads.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestUiFiles.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/ui/UiComponents.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct HudResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::string Prompt = "press_e";
    u32 Ammo = 12;
    bool Shown = true;
    std::string PanelStyle = "panel";
    std::vector<std::string> Items;
    core::Vec2 AimOffset{0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<HudResource>("Test HUD state")
                                                           .Field("Prompt", &HudResource::Prompt)
                                                           .Field("Ammo", &HudResource::Ammo)
                                                           .Field("Shown", &HudResource::Shown)
                                                           .Field("PanelStyle", &HudResource::PanelStyle)
                                                           .Field("Items", &HudResource::Items)
                                                           .Field("AimOffset", &HudResource::AimOffset)
                                                           .Build();
        return Descriptor;
    }
};

struct TypedRowItem {
    std::string Title;
    bool Done = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<TypedRowItem>("Test row")
                                                           .Field("Title", &TypedRowItem::Title)
                                                           .Field("Done", &TypedRowItem::Done)
                                                           .Build();
        return Descriptor;
    }
};

struct TypedRowsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<TypedRowItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<TypedRowsResource>("Test rows").Field("Rows", &TypedRowsResource::Rows).Build();
        return Descriptor;
    }
};

constexpr const char* HudScreen = R"({
  "schema_version": 5,
  "screen": "hud",
  "entities": [
    {"name": "root", "components": {
      "Node": {"width": "100%", "height": "100%", "flex_direction": "Column"}}},
    {"name": "prompt", "components": {
      "Node": {"height": "60px"},
      "Panel": {"style": "panel"},
      "Text": {"key": "hud.ammo", "style": "body"},
      "Visibility": {"value": "Inherited"},
      "UiBind": {"bindings": [
        {"to": "Text.args.ammo", "from": "Hud.ammo"},
        {"to": "Text.key", "from": "Hud.prompt"},
        {"to": "Panel.style", "from": "Hud.panel_style"},
        {"to": "Visibility.value", "from": "Hud.shown"}]},
      "ChildOf": {"parent": "root"}}},
    {"name": "inventory", "components": {
      "Node": {"flex_direction": "Column"},
      "UiList": {"from": "Hud.items", "template": "game://ui/slot.ui.json"},
      "ChildOf": {"parent": "root"}}}
  ]
})";

constexpr const char* SlotTemplate = R"({
  "schema_version": 5,
  "screen": "slot",
  "entities": [
    {"name": "slot", "components": {
      "Node": {"height": "40px"},
      "Panel": {"style": "button"}}},
    {"name": "label", "components": {
      "Node": {},
      "Text": {"key": "empty", "style": "body"},
      "UiBind": {"bindings": [{"to": "Text.key", "from": "item"}]},
      "ChildOf": {"parent": "slot"}}}
  ]
})";

core::Json Parse(std::string_view Text) {
    core::Result<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return test::ValueOf(Parsed);
}

struct BindTestWorld {
    world::World Game;
    std::string Template = SlotTemplate;
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [this](std::string_view Path) -> core::Result<std::vector<u8>> {
            if (Path == "game://ui/slot.ui.json") {
                return std::vector<u8>(Template.begin(), Template.end());
            }
            return test::MakeContentFileReader()(Path);
        },
    }};

    BindTestWorld() {
        Game.RegisterGameResource<HudResource>();
        REQUIRE(ui::RegisterUi(Ui));
        REQUIRE(Ui.LoadStyles());
        Ui.SetGameWorld(&Game);
    }

    HudResource& Hud() {
        return *Game.TryGetResource<HudResource>();
    }

    world::EntityId Find(std::string_view Name) {
        return Ui.GetWorld().FindEntityByName(Name);
    }

    void Update() {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    }

    std::vector<std::string> ItemKeys() {
        std::vector<std::string> Keys;
        const auto* Items = Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(Find(InventoryName));
        REQUIRE(Items != nullptr);
        for (const world::EntityRef& Item : Items->RowEntities) {
            const world::EntityId Slot = Ui.GetWorld().Resolve(Item);
            Ui.GetWorld().Each<ui::TextComponent, world::ChildOfComponent>(
                [&](world::EntityId, const ui::TextComponent& Text, const world::ChildOfComponent& Parent) {
                    if (Ui.GetWorld().Resolve(Parent.Parent) == Slot) {
                        Keys.emplace_back(Text.Key.GetText());
                    }
                }
            );
        }
        return Keys;
    }

    static constexpr const char* PromptName = "prompt";
    static constexpr const char* InventoryName = "inventory";
};

}  // namespace

TEST_CASE("A binding source reads and writes as Resource.field or item", "[ui][bind]") {
    using Codec = core::FieldCodec<ui::UiBindSource>;
    const core::Result<ui::UiBindSource> Field = Codec::FromJson(core::Json("Hud.ammo"));
    REQUIRE(Field);
    CHECK(Field->Resource == "Hud"_id);
    CHECK(Field->Field == "ammo");
    CHECK(Codec::ToJson(*Field) == core::Json("Hud.ammo"));
    const core::Result<ui::UiBindSource> Item = Codec::FromJson(core::Json("item"));
    REQUIRE(Item);
    CHECK(Item->Resource == ui::UiListItemSource);
    CHECK(Item->Field.empty());
    CHECK(Codec::ToJson(*Item) == core::Json("item"));

    const char* Broken = GENERATE("Hud", "Hud.", ".ammo", "Hud.a.b", "");
    INFO(Broken);
    CHECK_FALSE(Codec::FromJson(core::Json(Broken)));
    CHECK_FALSE(Codec::FromJson(core::Json(3)));
}

TEST_CASE("A binding reads and writes as {to, from}", "[ui][bind]") {
    using Codec = core::FieldCodec<ui::UiBinding>;
    const char* Written = GENERATE(
        R"({"to": "Text.args.ammo", "from": "Hud.ammo"})",
        R"({"to": "Text.key", "from": "Hud.prompt"})",
        R"({"to": "Text.style", "from": "Hud.prompt"})",
        R"({"to": "Panel.style", "from": "item.style"})",
        R"({"to": "Visibility.value", "from": "Hud.shown"})"
    );
    INFO(Written);
    const core::Result<ui::UiBinding> Parsed = Codec::FromJson(Parse(Written));
    REQUIRE(Parsed);
    CHECK(Codec::ToJson(*Parsed) == Parse(Written));
}

TEST_CASE("A broken binding is refused by its codec", "[ui][bind]") {
    const char* Broken = GENERATE(
        R"({"to": "Text.args.", "from": "Hud.ammo"})",
        R"({"to": "Text.color", "from": "Hud.ammo"})",
        R"({"to": "Text.key"})",
        R"({"to": "Text.key", "from": "Hud.prompt", "extra": 1})",
        R"({"to": "Text.key", "from": "Hud"})",
        R"(["Text.key", "Hud.prompt"])"
    );
    INFO(Broken);
    CHECK_FALSE(core::FieldCodec<ui::UiBinding>::FromJson(Parse(Broken)));
}

TEST_CASE("UiBind copies game resource fields into UI fields every frame", "[ui][bind]") {
    BindTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Update();
    const world::EntityId Prompt = Test.Find(BindTestWorld::PromptName);
    const auto* Text = Test.Ui.GetWorld().TryGet<ui::TextComponent>(Prompt);
    REQUIRE(Text != nullptr);
    CHECK(Text->Key == "press_e"_id);
    const core::Json* Ammo = Text->Args.Find("ammo");
    REQUIRE(Ammo != nullptr);
    CHECK(*Ammo == core::Json(12));
    CHECK(Test.Ui.GetWorld().Get<ui::TextRuntimeComponent>(Prompt).String == "press_e");

    Test.Hud().Ammo = 3;
    Test.Hud().Prompt = "reload";
    Test.Hud().PanelStyle = "button";
    Test.Hud().Shown = false;
    Test.Update();
    CHECK(*Text->Args.Find("ammo") == core::Json(3));
    CHECK(Text->Key == "reload"_id);
    CHECK(Test.Ui.GetWorld().Get<ui::PanelComponent>(Prompt).Style == "button"_id);
    CHECK(Test.Ui.GetWorld().Get<world::VisibilityComponent>(Prompt).Value == world::Visibility::Hidden);
    CHECK_FALSE(Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Prompt).Shown);

    Test.Hud().Shown = true;
    Test.Update();
    CHECK(Test.Ui.GetWorld().Get<world::VisibilityComponent>(Prompt).Value == world::Visibility::Inherited);
}

TEST_CASE("UiBind refreshes rows and scalar values together when the game world changes", "[ui][bind]") {
    world::World Other;
    Other.RegisterGameResource<HudResource>();
    Other.TryGetResource<HudResource>()->Items = {"shield"};
    Other.TryGetResource<HudResource>()->Prompt = "second";
    BindTestWorld Test;
    Test.Hud().Items = {"sword"};
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Update();
    const auto Prompt = Test.Find(BindTestWorld::PromptName);
    CHECK(Test.ItemKeys() == std::vector<std::string>{"sword"});
    Test.Ui.SetGameWorld(nullptr);
    Test.Update();
    Test.Ui.SetGameWorld(&Other);
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"shield"});
    CHECK(Test.Ui.GetWorld().Get<ui::TextComponent>(Prompt).Key == "second"_id);
    Test.Ui.SetGameWorld(&Test.Game);
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"sword"});
    CHECK(Test.Ui.GetWorld().Get<ui::TextComponent>(Prompt).Key == "press_e"_id);
}

TEST_CASE("A UiList keeps one template copy per item of its game array", "[ui][bind]") {
    BindTestWorld Test;
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Update();
    CHECK(Test.ItemKeys().empty());
    const usize ScreenEntities = Test.Ui.GetWorld().GetAliveEntityCount();

    Test.Hud().Items = {"sword", "shield", "potion"};
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"sword", "shield", "potion"});
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == ScreenEntities + 6u);
    const auto* Items = Test.Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(Test.Find(BindTestWorld::InventoryName));
    REQUIRE(Items != nullptr);
    CHECK(Items->ShownItemCount == 3u);
    const world::EntityId First = Test.Ui.GetWorld().Resolve(Items->RowEntities.front());
    const auto* FirstBox = Test.Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(First);
    const auto* SecondBox =
        Test.Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Test.Ui.GetWorld().Resolve(Items->RowEntities[1]));
    REQUIRE(FirstBox != nullptr);
    REQUIRE(SecondBox != nullptr);
    CHECK(SecondBox->PositionPixels.y == FirstBox->PositionPixels.y + 40.0f);

    Test.Hud().Items = {"axe"};
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"axe"});
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == ScreenEntities + 2u);
    CHECK(
        Test.Ui.GetWorld().Resolve(Test.Ui.GetWorld()
                                       .TryGet<ui::UiListRuntimeComponent>(Test.Find(BindTestWorld::InventoryName))
                                       ->RowEntities.front()) == First
    );

    Test.Hud().Items.clear();
    Test.Update();
    CHECK(Test.Ui.GetWorld().GetAliveEntityCount() == ScreenEntities);
}

TEST_CASE("A UiList lays its rows out in item order when a new row takes a freed entity", "[ui][bind]") {
    BindTestWorld Test;
    constexpr const char* Banner = R"({
      "schema_version": 5,
      "screen": "banner",
      "entities": [
        {"name": "banner", "components": {"Node": {"height": "10px"}}},
        {"name": "banner_line", "components": {"Node": {"height": "10px"}, "ChildOf": {"parent": "banner"}}}
      ]
    })";
    REQUIRE(Test.Ui.OpenScreen("game://ui/banner.ui.json", Parse(Banner)));
    REQUIRE(Test.Ui.OpenScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Hud().Items = {"sword"};
    Test.Update();
    // The banner's entities go first, so the next row spawned reuses an entity older than the sword's row.
    REQUIRE(Test.Ui.CloseScreen("game://ui/banner.ui.json"));
    Test.Hud().Items = {"sword", "shield"};
    Test.Update();
    REQUIRE(Test.ItemKeys() == std::vector<std::string>{"sword", "shield"});
    const auto* Items = Test.Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(Test.Find(BindTestWorld::InventoryName));
    REQUIRE(Items != nullptr);
    const auto RowTop = [&](usize Row) {
        const world::EntityId Entity = Test.Ui.GetWorld().Resolve(Items->RowEntities[Row]);
        return Test.Ui.GetWorld().Get<ui::NodeRuntimeComponent>(Entity).PositionPixels.y;
    };
    CHECK(RowTop(1) == RowTop(0) + 40.0f);
}

TEST_CASE("A control in a list row asks for its action with the row's UiList item", "[ui][bind]") {
    BindTestWorld Test;
    Test.Template = R"({
  "schema_version": 5,
  "screen": "slot",
  "entities": [
    {"name": "slot", "components": {
      "Node": {"height": "40px", "width": "200px"},
      "Panel": {},
      "Button": {"style": "button"},
      "UiAction": {"name": "slot.use"}}}
  ]
})";
    Test.Ui.SetActionNames({"slot.use"_id});
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Hud().Items = {"sword", "shield", "potion"};
    Test.Update();
    const auto* Items = Test.Ui.GetWorld().TryGet<ui::UiListRuntimeComponent>(Test.Find(BindTestWorld::InventoryName));
    REQUIRE(Items != nullptr);
    REQUIRE(Items->RowEntities.size() == 3u);
    const auto* Row =
        Test.Ui.GetWorld().TryGet<ui::NodeRuntimeComponent>(Test.Ui.GetWorld().Resolve(Items->RowEntities[2]));
    REQUIRE(Row != nullptr);
    const core::Vec2 OnRow = Row->PositionPixels + core::Vec2{10.0f, 10.0f};

    const ui::UiInputResult Used = Test.Ui.HandleInput(
        ui::UiInput{.PointerPresent = true, .PointerPixels = OnRow, .PointerPressed = true, .PointerReleased = true}
    );

    REQUIRE(Used.Actions.size() == 1u);
    CHECK(Used.Actions.front().Action == "slot.use"_id);
    CHECK(Used.Actions.front().Item == std::optional<u32>(2u));
    CHECK(Used.Actions.front().List == "inventory"_id);
}

namespace {

struct FieldRowItem {
    std::string Template;
    std::string Label;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<FieldRowItem>("Test row")
                                                           .Field("Template", &FieldRowItem::Template)
                                                           .Field("Label", &FieldRowItem::Label)
                                                           .Build();
        return Descriptor;
    }
};

struct FieldRowsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::vector<FieldRowItem> Rows;
    mutable usize WholeArrayReads = 0;
    mutable usize SizeReads = 0;
    mutable usize ElementReads = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = [] {
            auto Type =
                core::TypeBuilder<FieldRowsResource>("Test rows").Field("Rows", &FieldRowsResource::Rows).Build();
            auto& Field = Type.Fields.front();
            Field.ReadJson = [Original = Field.ReadJson](const void* Instance, core::FieldFilter Filter) {
                ++static_cast<const FieldRowsResource*>(Instance)->WholeArrayReads;
                return Original(Instance, Filter);
            };
            Field.GetArraySize = [Original = Field.GetArraySize](const void* Instance) {
                ++static_cast<const FieldRowsResource*>(Instance)->SizeReads;
                return Original(Instance);
            };
            Field.ReadArrayElementJson =
                [Original = Field.ReadArrayElementJson](const void* Instance, usize Index, core::FieldFilter Filter) {
                    ++static_cast<const FieldRowsResource*>(Instance)->ElementReads;
                    return Original(Instance, Index, Filter);
                };
            return Type;
        }();
        return Descriptor;
    }
};

std::string RowTemplate(std::string_view Name, std::string_view Height) {
    return std::format(
        R"({{
  "schema_version": 5,
  "screen": "{0}",
  "entities": [
    {{"name": "{0}", "components": {{
      "Node": {{"height": "{1}", "width": "200px"}},
      "Text": {{"key": "{{label}}", "style": "body"}},
      "UiBind": {{"bindings": [{{"to": "Text.args.label", "from": "item.label"}}]}}}}}}
  ]
}})",
        Name,
        Height
    );
}

constexpr const char* FieldRowsScreen = R"({
  "schema_version": 5,
  "screen": "rows",
  "entities": [
    {"name": "rows", "components": {
      "Node": {"width": "400px", "height": "300px", "flex_direction": "Column", "overflow_y": "Scroll"},
      "ScrollPosition": {},
      "UiList": {"from": "FieldRows.rows", "template": "game://ui/text_row.ui.json",
                 "item_templates": ["game://ui/bool_row.ui.json"], "virtual": true}}}
  ]
})";

}  // namespace

TEST_CASE("A list item can pick another of the list's templates by its template field", "[ui][bind]") {
    world::World Game;
    Game.RegisterGameResource<FieldRowsResource>();
    std::string BoolHeight = "24px";
    ui::UiWorld Ui{ui::UiWorldConfig{
        .ReadFile = [&BoolHeight](std::string_view Path) -> core::Result<std::vector<u8>> {
            std::string Text;
            if (Path == "game://ui/text_row.ui.json") {
                Text = RowTemplate("text_row", "24px");
            } else if (Path == "game://ui/bool_row.ui.json") {
                Text = RowTemplate("bool_row", BoolHeight);
            } else {
                return test::MakeContentFileReader()(Path);
            }
            return std::vector<u8>(Text.begin(), Text.end());
        },
    }};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);

    SECTION("list sync and all item bindings share one fresh array per update") {
        REQUIRE(Ui.LoadScreen("game://ui/rows.ui.json", Parse(FieldRowsScreen)));
        auto& Source = *Game.TryGetResource<FieldRowsResource>();
        Source.Rows.resize(100, FieldRowItem{.Template = "", .Label = "original"});
        Source.WholeArrayReads = 0;
        Source.SizeReads = 0;
        Source.ElementReads = 0;
        for (const char* Label : {"first", "changed"}) {
            Source.Rows.front().Label = Label;
            REQUIRE(Ui.Update(ui::UiFrameOptions{.DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}));
            const world::World& World = Ui.GetWorld();
            const auto& List = World.Get<ui::UiListRuntimeComponent>(World.FindEntityByName("rows"));
            REQUIRE(List.RowEntities.size() > 1u);
            CHECK(Source.WholeArrayReads == 0u);
            CHECK(Source.SizeReads == 1u);
            CHECK(Source.ElementReads == List.RowEntities.size());
            CHECK(Source.ElementReads < Source.Rows.size());
            Source.WholeArrayReads = 0;
            Source.SizeReads = 0;
            Source.ElementReads = 0;
            const auto& Text = World.Get<ui::TextComponent>(World.Resolve(List.RowEntities.front()));
            const core::Json* Bound = Text.Args.Find("label");
            REQUIRE(Bound != nullptr);
            CHECK(*Bound == core::Json(Label));
        }
    }

    SECTION("each row copies its item's template, and a row whose item changes template is made again") {
        REQUIRE(Ui.LoadScreen("game://ui/rows.ui.json", Parse(FieldRowsScreen)));
        auto& Rows = Game.TryGetResource<FieldRowsResource>()->Rows;
        Rows = {
            FieldRowItem{.Template = "", .Label = "name"},
            FieldRowItem{.Template = "game://ui/bool_row.ui.json", .Label = "enabled"},
        };
        const auto Update = [&Ui] {
            REQUIRE(Ui.Update(
                ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
            ));
        };
        const auto RowNames = [&Ui] {
            const world::World& World = Ui.GetWorld();
            const auto* List = World.TryGet<ui::UiListRuntimeComponent>(World.FindEntityByName("rows"));
            REQUIRE(List != nullptr);
            std::vector<std::string> Names;
            Names.reserve(List->RowEntities.size());
            for (const world::EntityRef& Row : List->RowEntities) {
                Names.push_back(World.Get<world::NameComponent>(World.Resolve(Row)).Name);
            }
            return Names;
        };
        Update();
        CHECK(RowNames() == std::vector<std::string>{"text_row", "bool_row"});

        Rows[0].Template = "game://ui/bool_row.ui.json";
        Update();
        CHECK(RowNames() == std::vector<std::string>{"bool_row", "bool_row"});
    }

    SECTION("a virtual list's templates have the same row height") {
        const test::ScopedConsoleSilence ConsoleSilence;
        BoolHeight = "30px";
        CHECK_FALSE(Ui.LoadScreen("game://ui/rows.ui.json", Parse(FieldRowsScreen)));
    }
}

TEST_CASE("A screen with a broken binding or list is refused", "[ui][bind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    BindTestWorld Test;

    const char* Broken = GENERATE(
        R"({"Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.key", "from": "Score.value"}]}})",
        R"({"Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.key", "from": "Hud.score"}]}})",
        R"({"Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.key", "from": "Hud.ammo"}]}})",
        R"({"Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.args.aim", "from": "Hud.aim_offset"}]}})",
        R"({"Node": {}, "Visibility": {"value": "Inherited"},
            "UiBind": {"bindings": [{"to": "Visibility.value", "from": "Hud.prompt"}]}})",
        R"({"Node": {}, "UiBind": {"bindings": [{"to": "Panel.style", "from": "Hud.panel_style"}]}})",
        R"({"Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.key", "from": "item"}]}})",
        R"({"Node": {}, "UiList": {"from": "Hud.ammo", "template": "game://ui/slot.ui.json"}})",
        R"({"Node": {}, "UiList": {"from": "Hud.items", "template": "game://ui/missing.ui.json"}})",
        R"({"Node": {}, "UiList": {"from": "item", "template": "game://ui/slot.ui.json"}})"
    );
    INFO(Broken);
    core::Json Screen = Parse(R"({"schema_version": 5, "screen": "a", "entities": [{"name": "a", "components": {}}]})");
    Screen["entities"][0]["components"] = Parse(Broken);
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/a.ui.json", Screen));
}

TEST_CASE("A screen whose list template is broken is refused", "[ui][bind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    BindTestWorld Test;
    Test.Template = GENERATE(
        R"({"schema_version": 5, "screen": "slot", "entities": [
            {"name": "a", "components": {"Node": {}}}, {"name": "b", "components": {"Node": {}}}]})",
        R"({"schema_version": 5, "screen": "slot", "entities": [{"name": "a", "components": {
            "Node": {}, "Text": {"key": "a", "style": "body"},
            "UiBind": {"bindings": [{"to": "Text.key", "from": "item.name"}]}}}]})",
        R"({"schema_version": 5, "screen": "slot", "entities": [{"name": "a", "components": {
            "Node": {}, "Panel": {"style": "missing"}}}]})",
        R"({"schema_version": 5, "screen": "slot", "entities": [{"name": "a", "components": {
            "Node": {}, "UiList": {"from": "Hud.items", "template": "game://ui/slot.ui.json"}}}]})",
        R"({"schema_version": 5, "screen": "slot", "entities": [{"components": {"Node": {}}}]})",
        R"({"schema_version": 5, "screen": "slot", "entities": [
            {"name": "slot", "components": {"Node": {}}},
            {"name": "label", "components": {"Node": {}, "ChildOf": {"parent": "missing"}}}]})",
        R"({"schema_version": 5,)"
    );
    INFO(Test.Template);
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
}

TEST_CASE("A row binding to a field its item does not have, or of another type, is refused", "[ui][bind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    BindTestWorld Test;
    Test.Game.RegisterGameResource<TypedRowsResource>();
    const core::Json Screen = Parse(R"({"schema_version": 5, "screen": "rows", "entities": [
        {"name": "rows", "components": {
            "Node": {}, "UiList": {"from": "TypedRows.rows", "template": "game://ui/slot.ui.json"}}}]})");
    const auto LoadsWithRowField = [&](std::string_view Field) {
        Test.Template = std::format(
            R"({{"schema_version": 5, "screen": "slot", "entities": [{{"name": "row", "components": {{
                "Node": {{}}, "Text": {{"key": "a", "style": "body"}},
                "UiBind": {{"bindings": [{{"to": "Text.key", "from": "item.{}"}}]}}}}}}]}})",
            Field
        );
        return Test.Ui.LoadScreen("game://ui/rows.ui.json", Screen).has_value();
    };
    REQUIRE(LoadsWithRowField("title"));
    CHECK_FALSE(LoadsWithRowField("titel"));
    CHECK_FALSE(LoadsWithRowField("done"));
}

TEST_CASE("Bindings need the game world", "[ui][bind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    BindTestWorld Test;
    Test.Ui.SetGameWorld(nullptr);
    const core::Result<void> Loaded = Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen));
    REQUIRE_FALSE(Loaded);
    CHECK(Loaded.error().Code == core::ErrorCode::Refused);
}

TEST_CASE("A list template opened alone shows its preview item", "[ui][bind][preview]") {
    BindTestWorld Test;
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/slot.ui.json", Parse(SlotTemplate)));

    core::Json Previewed = Parse(SlotTemplate);
    Previewed["preview_item"] = "sword";
    REQUIRE(Test.Ui.LoadScreen("game://ui/slot.ui.json", Previewed));
    Test.Update();
    const world::EntityId Label = Test.Find("label");
    CHECK(Test.Ui.GetWorld().Get<ui::TextComponent>(Label).Key == "sword"_id);

    Previewed["preview_item"] = 3;
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/slot.ui.json", Previewed));
    Previewed["preview_item"] = test::ValueOf(core::Json::Parse("[1, 2]"));
    CHECK_FALSE(Test.Ui.LoadScreen("game://ui/slot.ui.json", Previewed));

    Previewed["preview_item"] = "sword";
    Test.Template = core::ToCompactJsonText(Previewed);
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Hud().Items = {"potion"};
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"potion"});
}

TEST_CASE("A list template opened alone shows the lists of its preview item", "[ui][bind][preview]") {
    BindTestWorld Test;
    core::Json Bag = Parse(R"({"schema_version": 5, "screen": "bag", "preview_item": {"things": ["sword", "shield"]},
        "entities": [{"name": "bag", "components": {"Node": {}}}]})");
    core::Json List = Parse(R"({"components": {"Node": {}, "ChildOf": {"parent": "bag"},
        "UiList": {"from": "item.things", "template": "game://ui/slot.ui.json"}}})");
    List["name"] = BindTestWorld::InventoryName;
    Bag["entities"].PushBack(std::move(List));
    REQUIRE(Test.Ui.LoadScreen("game://ui/bag.ui.json", Bag));
    Test.Update();
    CHECK(Test.ItemKeys() == std::vector<std::string>{"sword", "shield"});
}

namespace {

struct MeterResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    std::string Fill = "25%";
    std::string Height = "12px";
    std::string Left = "50%";
    std::string Top = "6px";
    std::string Payload = "game://prefabs/crate.prefab.json";
    std::string Texture = "thumbnail_crate";
    bool Disabled = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<MeterResource>("Test meter")
                                                           .Field("Fill", &MeterResource::Fill)
                                                           .Field("Height", &MeterResource::Height)
                                                           .Field("Left", &MeterResource::Left)
                                                           .Field("Top", &MeterResource::Top)
                                                           .Field("Payload", &MeterResource::Payload)
                                                           .Field("Texture", &MeterResource::Texture)
                                                           .Field("Disabled", &MeterResource::Disabled)
                                                           .Build();
        return Descriptor;
    }
};

constexpr const char* MeterScreen = R"({
  "schema_version": 5,
  "screen": "meter",
  "entities": [
    {"name": "track", "components": {
      "Node": {"width": "400px", "height": "40px"}}},
    {"name": "fill", "components": {
      "ChildOf": {"parent": "track"},
      "Node": {"width": "0px", "height": "0px"},
      "UiBind": {"bindings": [{"to": "Node.width", "from": "Meter.fill"}, {"to": "Node.height", "from": "Meter.height"}]}}},
    {"name": "tile", "components": {
      "ChildOf": {"parent": "track"},
      "Node": {"position_type": "Absolute", "width": "20px", "height": "20px"}, "Button": {"style": "button"},
      "DragSource": {"payload": ""}, "TextureNode": {"texture": ""}, "DrawingNode": {"drawing": ""},
      "UiBind": {"bindings": [{"to": "Node.left", "from": "Meter.left"}, {"to": "Node.top", "from": "Meter.top"},
        {"to": "DragSource.payload", "from": "Meter.payload"},
        {"to": "TextureNode.texture", "from": "Meter.texture"},
        {"to": "DrawingNode.drawing", "from": "Meter.texture"}, {"to": "Button.disabled", "from": "Meter.disabled"}]}}}
  ]
})";

}  // namespace

TEST_CASE("A binding sets a Node's left and top edges, width and height from a length string", "[ui][bind]") {
    world::World Game;
    Game.RegisterGameResource<MeterResource>();
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/meter.ui.json", Parse(MeterScreen)));
    const auto Update = [&Ui] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    };
    Update();
    const world::World& World = Ui.GetWorld();
    const world::EntityId Fill = World.FindEntityByName("fill");
    CHECK(World.Get<ui::NodeComponent>(Fill).Width == ui::UiLength::Percent(25.0f));
    CHECK(World.Get<ui::NodeComponent>(Fill).Height == ui::UiLength::Px(12.0f));
    CHECK(World.Get<ui::NodeRuntimeComponent>(Fill).SizePixels.x == 100.0f);
    const world::EntityId Tile = World.FindEntityByName("tile");
    CHECK(World.Get<ui::NodeComponent>(Tile).Left == ui::UiLength::Percent(50.0f));
    CHECK(
        World.Get<ui::NodeRuntimeComponent>(Tile).PositionPixels.x ==
        World.Get<ui::NodeRuntimeComponent>(World.FindEntityByName("track")).PositionPixels.x + 200.0f
    );
    CHECK(World.Get<ui::NodeComponent>(Tile).Top == ui::UiLength::Px(6.0f));
    CHECK(
        World.Get<ui::NodeRuntimeComponent>(Tile).PositionPixels.y ==
        World.Get<ui::NodeRuntimeComponent>(World.FindEntityByName("track")).PositionPixels.y + 6.0f
    );

    Game.TryGetResource<MeterResource>()->Fill = "not a length";
    Update();
    CHECK(World.Get<ui::NodeComponent>(Fill).Width == ui::UiLength::Percent(25.0f));
}

namespace {

struct DrawerResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<DrawerResource>("Test drawer").Field("Open", &DrawerResource::Open).Build();
        return Descriptor;
    }
};

constexpr const char* DrawerScreen = R"({
  "schema_version": 5,
  "screen": "drawer",
  "entities": [
    {"uuid": "6f6b0c64-0000-4000-8000-0000000000e1", "name": "column", "components": {
      "Node": {"width": "400px", "height": "300px", "flex_direction": "Column"}}},
    {"uuid": "6f6b0c64-0000-4000-8000-0000000000e2", "name": "view", "components": {
      "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-0000000000e1"},
      "Node": {"flex_grow_factor": 1}}},
    {"uuid": "6f6b0c64-0000-4000-8000-0000000000e3", "name": "drawer", "components": {
      "ChildOf": {"parent": "6f6b0c64-0000-4000-8000-0000000000e1"},
      "Node": {"height": "100px", "flex_shrink_factor": 0},
      "UiBind": {"bindings": [{"to": "Node.display", "from": "Drawer.open"}]}}}
  ]
})";

}  // namespace

TEST_CASE("A binding takes a Node out of the layout and puts it back", "[ui][bind]") {
    world::World Game;
    Game.RegisterGameResource<DrawerResource>();
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/drawer.ui.json", Parse(DrawerScreen)));
    const auto Update = [&Ui] {
        REQUIRE(Ui.Update(
            ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080}
        ));
    };
    Update();
    const world::World& World = Ui.GetWorld();
    const world::EntityId Drawer = World.FindEntityByName("drawer");
    CHECK(World.Get<ui::NodeComponent>(Drawer).Display == ui::UiDisplay::None);
    CHECK_FALSE(Ui.FindNodeRect("drawer").has_value());
    CHECK(World.Get<ui::NodeRuntimeComponent>(World.FindEntityByName("view")).SizePixels.y == 300.0f);

    Game.TryGetResource<DrawerResource>()->Open = true;
    Update();
    CHECK(World.Get<ui::NodeComponent>(Drawer).Display == ui::UiDisplay::Flex);
    CHECK(World.Get<ui::NodeRuntimeComponent>(Drawer).SizePixels.y == 100.0f);
    CHECK(World.Get<ui::NodeRuntimeComponent>(World.FindEntityByName("view")).SizePixels.y == 200.0f);
}

TEST_CASE(
    "A binding sets a DragSource's payload, a TextureNode's and DrawingNode's name and a Button's disabled",
    "[ui][bind]"
) {
    world::World Game;
    Game.RegisterGameResource<MeterResource>();
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/meter.ui.json", Parse(MeterScreen)));
    REQUIRE(
        Ui.Update(ui::UiFrameOptions{.DeltaSec = 1.0 / 60.0, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080})
    );
    const world::World& World = Ui.GetWorld();
    const world::EntityId Tile = World.FindEntityByName("tile");
    CHECK(World.Get<ui::DragSourceComponent>(Tile).Payload == "game://prefabs/crate.prefab.json");
    CHECK(World.Get<ui::TextureNodeComponent>(Tile).Texture == "thumbnail_crate"_id);
    CHECK(World.Get<ui::DrawingNodeComponent>(Tile).Drawing == "thumbnail_crate"_id);
    CHECK(World.Get<ui::ButtonComponent>(Tile).Disabled);
}

namespace {

struct NeedleResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    core::Vec2 Offset{12.0f, -4.0f};
    core::Vec2 Scale{2.0f, 0.5f};
    f32 AngleDeg = 30.0f;
    f32 Opacity = 0.25f;
    u32 Hits = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<NeedleResource>("Test needle")
                                                           .Field("Offset", &NeedleResource::Offset)
                                                           .Field("Scale", &NeedleResource::Scale)
                                                           .Field("AngleDeg", &NeedleResource::AngleDeg)
                                                           .Field("Opacity", &NeedleResource::Opacity)
                                                           .Field("Hits", &NeedleResource::Hits)
                                                           .Build();
        return Descriptor;
    }
};

constexpr const char* NeedleScreen = R"({
  "schema_version": 5,
  "screen": "needle",
  "entities": [
    {"name": "needle", "components": {
      "Node": {"width": "100px", "height": "100px"}, "UiTransform": {}, "UiOpacity": {},
      "UiBind": {"bindings": [{"to": "UiTransform.translation_pixels", "from": "Needle.offset"},
        {"to": "UiTransform.scale", "from": "Needle.scale"}, {"to": "UiTransform.rotation", "from": "Needle.angle_deg"},
        {"to": "UiOpacity.value", "from": "Needle.opacity"}]}}},
    {"name": "stamp", "components": {
      "Node": {"width": "100px", "height": "100px"},
      "UiAnimation": {"keys": [{"time_sec": 0, "opacity": 0}, {"time_sec": 1}]},
      "UiBind": {"bindings": [{"to": "UiAnimation.replay_trigger", "from": "Needle.hits"}]}}},
    {"name": "bump", "components": {
      "Node": {"width": "100px", "height": "100px"},
      "UiAnimation": {"autoplay": false, "keys": [{"time_sec": 0, "opacity": 0}, {"time_sec": 1}]},
      "UiBind": {"bindings": [{"to": "UiAnimation.replay_trigger", "from": "Needle.hits"}]}}}
  ]
})";

}  // namespace

TEST_CASE("A binding moves, scales, turns and fades a Node and plays its clip again", "[ui][bind][clip]") {
    world::World Game;
    Game.RegisterGameResource<NeedleResource>();
    ui::UiWorld Ui{ui::UiWorldConfig{.ReadFile = test::MakeContentFileReader()}};
    REQUIRE(ui::RegisterUi(Ui));
    REQUIRE(Ui.LoadStyles());
    Ui.SetGameWorld(&Game);
    REQUIRE(Ui.LoadScreen("game://ui/needle.ui.json", Parse(NeedleScreen)));
    const auto Update = [&Ui](f64 DeltaSec) {
        REQUIRE(
            Ui.Update(ui::UiFrameOptions{.DeltaSec = DeltaSec, .DisplayWidthPixels = 1920, .DisplayHeightPixels = 1080})
        );
    };
    Update(0.0);
    const world::World& World = Ui.GetWorld();
    const world::EntityId Needle = World.FindEntityByName("needle");
    CHECK(World.Get<ui::UiTransformComponent>(Needle).TranslationPixels == core::Vec2{12.0f, -4.0f});
    CHECK(World.Get<ui::UiTransformComponent>(Needle).Scale == core::Vec2{2.0f, 0.5f});
    CHECK(World.Get<ui::UiTransformComponent>(Needle).Rotation.Value == 30.0f);
    CHECK(World.Get<ui::UiOpacityComponent>(Needle).Value == 0.25f);

    const auto OpacityOf = [&World](std::string_view Name) {
        return World.Get<ui::UiAnimationRuntimeComponent>(World.FindEntityByName(Name)).Opacity;
    };
    CHECK(OpacityOf("stamp") == 0.0f);
    CHECK(OpacityOf("bump") == 1.0f);
    Update(2.0);
    CHECK(OpacityOf("stamp") == 1.0f);
    Game.TryGetResource<NeedleResource>()->Hits = 1;
    Update(0.5);
    CHECK(OpacityOf("stamp") == 0.0f);
    CHECK(OpacityOf("bump") == 0.0f);
    Update(0.5);
    CHECK(OpacityOf("stamp") == 0.5f);
    CHECK(OpacityOf("bump") == 0.5f);
}

TEST_CASE("A Splitter in a list row template points to that row's spawned sibling Node", "[ui][bind][splitter]") {
    BindTestWorld Test;
    Test.Template = R"({
  "schema_version": 5,
  "screen": "slot",
  "entities": [
    {"name": "row", "components": {"Node": {"height": "40px"}}},
    {"name": "left", "components": {"Node": {"width": "120px"}, "ChildOf": {"parent": "row"}}},
    {"name": "divider", "components": {
      "Node": {"width": "8px"},
      "Button": {"style": "button"},
      "Splitter": {"target": "left"},
      "ChildOf": {"parent": "row"}}}
  ]
})";
    REQUIRE(Test.Ui.LoadScreen("game://ui/hud.ui.json", Parse(HudScreen)));
    Test.Hud().Items = {"a", "b"};
    Test.Update();

    const world::World& World = Test.Ui.GetWorld();
    std::vector<world::EntityId> Targets;
    World.Each<ui::SplitterComponent, world::ChildOfComponent>(
        [&](world::EntityId, const ui::SplitterComponent& Splitter, const world::ChildOfComponent& Parent) {
            const world::EntityId Sibling = World.Resolve(Splitter.Target);
            REQUIRE(Sibling.IsValid());
            CHECK(World.Get<world::ChildOfComponent>(Sibling).Parent.Id == Parent.Parent.Id);
            Targets.push_back(Sibling);
        }
    );
    REQUIRE(Targets.size() == 2u);
    CHECK(Targets[0] != Targets[1]);
}
