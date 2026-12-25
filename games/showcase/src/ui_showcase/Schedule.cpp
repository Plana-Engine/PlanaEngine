#include "plana/games/showcase/ui_showcase/Schedule.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <span>
#include <string_view>

#include "plana/gameplay/GameModule.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId SchedulePage = "schedule"_id;
constexpr u32 DigitFlaps = 10;

using UpdateScheduleWorld = gameplay::GameWorld<
    world::Reads<UiPagesResource, ScheduledEventComponent, ScheduleBoardComponent>,
    world::Writes<ScheduleResource>>;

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
    const ScheduleBoardComponent& Board;
    const ScheduledEventComponent& Before;
    const ScheduledEventComponent& Now;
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

    [[nodiscard]] ScheduleItem Row() const {
        ScheduleItem Item;
        for (usize Place = 0; Place < std::min(Before.Time.size(), Now.Time.size()); ++Place) {
            Item.Digits.push_back(
                Digit(static_cast<u32>(Before.Time[Place] - '0'), static_cast<u32>(Now.Time[Place] - '0'))
            );
        }
        Item.Event.push_back(Word("event", Board.Events, Before.Event, Now.Event));
        Item.Channel.push_back(Digit(Before.Channel, Now.Channel));
        Item.Remark.push_back(Word("remark", Board.Remarks, Before.Remark, Now.Remark));
        return Item;
    }
};

void UpdateSchedule(UpdateScheduleWorld& World) {
    ScheduleResource& Shown = World.GetResource<ScheduleResource>();
    const UiPagesResource& UiPages = World.GetResource<UiPagesResource>();
    const world::EntityId Entity = World.Find<ScheduleBoardComponent>();
    if (UiPages.Title != SchedulePage || !Entity.IsValid()) {
        return;
    }
    const ScheduleBoardComponent& Board = World.Get<ScheduleBoardComponent>(Entity);
    std::vector<ScheduledEventComponent> Events;
    World.Each<ScheduledEventComponent>([&](world::EntityId /*Entity*/, const ScheduledEventComponent& Event) {
        Events.push_back(Event);
    });
    std::ranges::sort(Events, {}, &ScheduledEventComponent::Order);
    Shown.Rows.clear();
    if (Events.empty() || Board.Events.empty() || Board.Remarks.empty() || Board.StaySec <= 0.0f) {
        return;
    }
    const f32 Turns = std::floor(UiPages.OpenSec / Board.StaySec);
    const auto Gone = static_cast<usize>(Turns);
    const f32 TurnSec = UiPages.OpenSec - (Turns * Board.StaySec);
    for (u32 Row = 0; Row < Board.Rows; ++Row) {
        const RowTurn Turn{
            .Board = Board,
            .Before = Events[(Row + Gone + Events.size() - 1) % Events.size()],
            .Now = Events[(Row + Gone) % Events.size()],
            .Sec = TurnSec - (static_cast<f32>(Row) * Board.RowDelaySec),
        };
        Shown.Rows.push_back(Turn.Row());
    }
}

}  // namespace

const core::TypeDescriptor& ScheduledEventComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScheduledEventComponent>("UI showcase: an event on the board")
            .Field("Order", &ScheduledEventComponent::Order)
            .Field("Time", &ScheduledEventComponent::Time)
            .Describe("Four digits")
            .Field("Event", &ScheduledEventComponent::Event)
            .Describe("Its text is the key event.<Event>")
            .Field("Channel", &ScheduledEventComponent::Channel)
            .Field("Remark", &ScheduledEventComponent::Remark)
            .Describe("Its text is the key remark.<Remark>")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ScheduleBoardComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScheduleBoardComponent>("UI showcase: how the split-flap board turns")
            .Field("Rows", &ScheduleBoardComponent::Rows)
            .Field("FlapSec", &ScheduleBoardComponent::FlapSec)
            .Describe("One flap")
            .Field("RowDelaySec", &ScheduleBoardComponent::RowDelaySec)
            .Describe("How much later each row starts")
            .Field("StaySec", &ScheduleBoardComponent::StaySec)
            .Describe("Until the first event leaves and the others move up")
            .Field("Events", &ScheduleBoardComponent::Events)
            .Describe("In the order their flaps hang")
            .Field("Remarks", &ScheduleBoardComponent::Remarks)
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

const core::TypeDescriptor& ScheduleItem::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ScheduleItem>("UI showcase: a row of the board")
                                                       .Field("Digits", &ScheduleItem::Digits)
                                                       .Field("Event", &ScheduleItem::Event)
                                                       .Field("Channel", &ScheduleItem::Channel)
                                                       .Field("Remark", &ScheduleItem::Remark)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ScheduleResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ScheduleResource>("UI showcase: the board as it hangs now")
            .Field("Rows", &ScheduleResource::Rows)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterScheduleComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ScheduledEventComponent>();
    Components.RegisterComponent<ScheduleBoardComponent>();
    Components.RegisterGameResource<ScheduleResource>();
}

void RegisterScheduleSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_schedule", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateSchedule
    );
}

}  // namespace plana::games::showcase
