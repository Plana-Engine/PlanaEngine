#include "plana/games/showcase/ui_showcase/Departures.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId DeparturesPage = "departures"_id;
constexpr u32 DigitFlaps = 10;

using UpdateDeparturesWorld = gameplay::GameWorld<
    world::Reads<UiPagesResource, DepartureComponent, DepartureBoardComponent>,
    world::Writes<DeparturesResource>>;

struct TurningFlap {
    u32 Shown = 0;
    core::Vec2 Scale{1.0f, 1.0f};
};

// A cell with Count flaps falls from From to To, always forward.
[[nodiscard]] TurningFlap TurnFlaps(u32 From, u32 To, u32 Count, f32 Sec, f32 FlapSec) {
    const u32 Steps = (To + Count - From) % Count;
    const f32 Fallen = FlapSec > 0.0f ? std::max(Sec, 0.0f) / FlapSec : static_cast<f32>(Steps);
    if (Fallen >= static_cast<f32>(Steps)) {
        return TurningFlap{.Shown = To};
    }
    const f32 Whole = std::floor(Fallen);
    const f32 Part = Fallen - Whole;
    return TurningFlap{
        .Shown = (From + static_cast<u32>(Whole) + (Part >= 0.5f ? 1u : 0u)) % Count,
        .Scale = core::Vec2{1.0f, std::abs(1.0f - (2.0f * Part))},
    };
}

[[nodiscard]] u32 IndexIn(std::span<const core::StringId> Names, core::StringId Name) {
    const auto Found = std::ranges::find(Names, Name);
    return Found == Names.end() ? 0u : static_cast<u32>(Found - Names.begin());
}

struct RowTurn {
    const DepartureBoardComponent& Board;
    const DepartureComponent& Before;
    const DepartureComponent& Now;
    f32 Sec = 0.0f;

    [[nodiscard]] FlapItem Digit(u32 From, u32 To) const {
        const TurningFlap Flap = TurnFlaps(From, To, DigitFlaps, Sec, Board.FlapSec);
        return FlapItem{.Key = "board.digit", .Digit = std::format("{}", Flap.Shown), .FlapScale = Flap.Scale};
    }

    [[nodiscard]] FlapItem Word(
        std::string_view Prefix,
        std::span<const core::StringId> Words,
        core::StringId From,
        core::StringId To
    ) const {
        const TurningFlap Flap =
            TurnFlaps(IndexIn(Words, From), IndexIn(Words, To), static_cast<u32>(Words.size()), Sec, Board.FlapSec);
        return FlapItem{.Key = std::format("{}.{}", Prefix, Words[Flap.Shown].GetText()), .FlapScale = Flap.Scale};
    }

    [[nodiscard]] DepartureItem Row() const {
        DepartureItem Item;
        for (usize Place = 0; Place < std::min(Before.Time.size(), Now.Time.size()); ++Place) {
            Item.Digits.push_back(
                Digit(static_cast<u32>(Before.Time[Place] - '0'), static_cast<u32>(Now.Time[Place] - '0'))
            );
        }
        Item.Place.push_back(Word("place", Board.Places, Before.Place, Now.Place));
        Item.Pier.push_back(Digit(Before.Pier, Now.Pier));
        Item.Remark.push_back(Word("remark", Board.Remarks, Before.Remark, Now.Remark));
        return Item;
    }
};

void UpdateDepartures(UpdateDeparturesWorld& World) {
    DeparturesResource& Shown = World.GetResource<DeparturesResource>();
    const UiPagesResource& UiPages = World.GetResource<UiPagesResource>();
    const world::EntityId Entity = World.Find<DepartureBoardComponent>();
    if (UiPages.Title != DeparturesPage || !Entity.IsValid()) {
        return;
    }
    const DepartureBoardComponent& Board = World.Get<DepartureBoardComponent>(Entity);
    std::vector<DepartureComponent> Boats;
    World.Each<DepartureComponent>([&](world::EntityId /*Entity*/, const DepartureComponent& Boat) {
        Boats.push_back(Boat);
    });
    std::ranges::sort(Boats, {}, &DepartureComponent::Order);
    Shown.Rows.clear();
    if (Boats.empty() || Board.Places.empty() || Board.Remarks.empty() || Board.StaySec <= 0.0f) {
        return;
    }
    const f32 Turns = std::floor(UiPages.OpenSec / Board.StaySec);
    const auto Gone = static_cast<usize>(Turns);
    const f32 TurnSec = UiPages.OpenSec - (Turns * Board.StaySec);
    for (u32 Row = 0; Row < Board.Rows; ++Row) {
        const RowTurn Turn{
            .Board = Board,
            .Before = Boats[(Row + Gone + Boats.size() - 1) % Boats.size()],
            .Now = Boats[(Row + Gone) % Boats.size()],
            .Sec = TurnSec - (static_cast<f32>(Row) * Board.RowDelaySec),
        };
        Shown.Rows.push_back(Turn.Row());
    }
}

}  // namespace

const core::TypeDescriptor& DepartureComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DepartureComponent>("UI showcase: a boat on the board")
            .Field("Order", &DepartureComponent::Order)
            .Field("Time", &DepartureComponent::Time)
            .Describe("Four digits")
            .Field("Place", &DepartureComponent::Place)
            .Describe("Its text is the key place.<Place>")
            .Field("Pier", &DepartureComponent::Pier)
            .Field("Remark", &DepartureComponent::Remark)
            .Describe("Its text is the key remark.<Remark>")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DepartureBoardComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DepartureBoardComponent>("UI showcase: how the split-flap board turns")
            .Field("Rows", &DepartureBoardComponent::Rows)
            .Field("FlapSec", &DepartureBoardComponent::FlapSec)
            .Describe("One flap")
            .Field("RowDelaySec", &DepartureBoardComponent::RowDelaySec)
            .Describe("How much later each row starts")
            .Field("StaySec", &DepartureBoardComponent::StaySec)
            .Describe("Until the first boat leaves and the others move up")
            .Field("Places", &DepartureBoardComponent::Places)
            .Describe("In the order their flaps hang")
            .Field("Remarks", &DepartureBoardComponent::Remarks)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FlapItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<FlapItem>("UI showcase: a cell of the board")
                                                       .Field("Key", &FlapItem::Key)
                                                       .Field("Digit", &FlapItem::Digit)
                                                       .Describe("The arg {digit} of its text")
                                                       .Field("FlapScale", &FlapItem::FlapScale)
                                                       .Describe("The falling flap: full, flat, full")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DepartureItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DepartureItem>("UI showcase: a row of the board")
                                                       .Field("Digits", &DepartureItem::Digits)
                                                       .Field("Place", &DepartureItem::Place)
                                                       .Field("Pier", &DepartureItem::Pier)
                                                       .Field("Remark", &DepartureItem::Remark)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DeparturesResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DeparturesResource>("UI showcase: the board as it hangs now")
            .Field("Rows", &DeparturesResource::Rows)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void RegisterDeparturesComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DepartureComponent>();
    Components.RegisterComponent<DepartureBoardComponent>();
    Components.RegisterGameResource<DeparturesResource>();
}

void RegisterDeparturesSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_departures", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateDepartures
    );
}

}  // namespace plana::games::showcase
