#include "plana/games/showcase/ui_showcase/Report.h"

#include <algorithm>
#include <cmath>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/Numbers.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId ReportPage = "results"_id;
constexpr core::StringId AgainAction = "ui_showcase.report_again"_id;

using UpdateReportWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, UiPagesResource, ReportComponent, world::FixedTime>,
    world::Writes<ReportResource>>;

[[nodiscard]] std::string CountedTo(u32 Amount, f32 Sec, f32 CountSec) {
    const f32 Part = CountSec > 0.0f ? std::clamp(Sec / CountSec, 0.0f, 1.0f) : 1.0f;
    const f32 Eased = 1.0f - ((1.0f - Part) * (1.0f - Part));
    return WithCommas(static_cast<u32>(std::lround(static_cast<f32>(Amount) * Eased)));
}

void UpdateReport(UpdateReportWorld& World) {
    ReportResource& Shown = World.GetResource<ReportResource>();
    const world::EntityId Entity = World.Find<ReportComponent>();
    if (!Entity.IsValid()) {
        return;
    }
    const ReportComponent& Report = World.Get<ReportComponent>(Entity);
    const UiPagesResource& UiPages = World.GetResource<UiPagesResource>();
    const bool Again = std::ranges::contains(
        World.ReadMessages<gameplay::UiActionMessage>(),
        AgainAction,
        &gameplay::UiActionMessage::Action
    );
    Shown.PlayedSec = UiPages.Title != ReportPage || UiPages.OpenSec == 0.0f || Again
        ? 0.0f
        : Shown.PlayedSec + World.GetResource<world::FixedTime>().DeltaSec;
    Shown.Lines.clear();
    f32 StartSec = Report.FirstLineSec;
    for (const ReportLine& Line : Report.Lines) {
        if (Shown.PlayedSec >= StartSec) {
            Shown.Lines.push_back(
                ReportLineItem{
                    .NameKey = std::format("report.{}", Line.Name.GetText()),
                    .Amount = CountedTo(Line.Amount, Shown.PlayedSec - StartSec, Report.CountSec),
                    .Record = Line.Record,
                }
            );
        }
        StartSec += Report.LineSec;
    }
    Shown.ScoreShown = Shown.PlayedSec >= StartSec;
    Shown.Score = CountedTo(Report.Score, Shown.PlayedSec - StartSec, Report.CountSec);
    const bool GradeIn = Shown.PlayedSec >= StartSec + Report.CountSec;
    Shown.GradePlays += GradeIn && !Shown.GradeShown ? 1u : 0u;
    Shown.GradeShown = GradeIn;
    Shown.GradeKey = std::format("grade.{}", Report.Grade.GetText());
}

}  // namespace

const core::TypeDescriptor& ReportLine::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ReportLine>("UI showcase: a line of the results")
                                                       .Field("Name", &ReportLine::Name)
                                                       .Describe("Its text is the key report.<Name>")
                                                       .Field("Amount", &ReportLine::Amount)
                                                       .Field("Record", &ReportLine::Record)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReportComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReportComponent>("UI showcase: the results of a round and how they come in")
            .Field("Lines", &ReportComponent::Lines)
            .Field("Score", &ReportComponent::Score)
            .Field("Grade", &ReportComponent::Grade)
            .Describe("Its text is the key grade.<Grade>")
            .Field("FirstLineSec", &ReportComponent::FirstLineSec)
            .Describe("When the first line comes in")
            .Field("LineSec", &ReportComponent::LineSec)
            .Describe("Between two lines")
            .Field("CountSec", &ReportComponent::CountSec)
            .Describe("How long a number counts up")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReportLineItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReportLineItem>("UI showcase: a line of the results, as the screen shows it")
            .Field("NameKey", &ReportLineItem::NameKey)
            .Field("Amount", &ReportLineItem::Amount)
            .Field("Record", &ReportLineItem::Record)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReportResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReportResource>("UI showcase: the results that have come in so far")
            .Field("PlayedSec", &ReportResource::PlayedSec)
            .ReadOnlyNotSaved()
            .Field("Lines", &ReportResource::Lines)
            .ReadOnlyNotSaved()
            .Field("Score", &ReportResource::Score)
            .ReadOnlyNotSaved()
            .Field("GradeKey", &ReportResource::GradeKey)
            .ReadOnlyNotSaved()
            .Field("ScoreShown", &ReportResource::ScoreShown)
            .ReadOnlyNotSaved()
            .Field("GradeShown", &ReportResource::GradeShown)
            .ReadOnlyNotSaved()
            .Field("GradePlays", &ReportResource::GradePlays)
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void RegisterReportComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ReportComponent>();
    Components.RegisterGameResource<ReportResource>();
    Components.RegisterUiAction(AgainAction.GetText());
}

void RegisterReportSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_report", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateReport
    );
}

}  // namespace plana::games::showcase
