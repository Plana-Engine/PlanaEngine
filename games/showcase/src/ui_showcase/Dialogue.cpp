#include "plana/games/showcase/ui_showcase/Dialogue.h"

#include <algorithm>
#include <format>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/UiAction.h"
#include "plana/games/showcase/ui_showcase/UiPages.h"
#include "plana/world/Time.h"

namespace plana::games::showcase {

namespace {

constexpr core::StringId DialoguePage = "dialogue"_id;
constexpr core::StringId ContinueAction = "ui_showcase.continue_dialogue"_id;
constexpr core::StringId AnswerAction = "ui_showcase.answer"_id;

using UpdateDialogueWorld = gameplay::GameWorld<
    world::Reads<gameplay::UiActionMessage, UiPagesResource, world::FixedTime>,
    world::Writes<DialogueResource, DialogueComponent>>;

void GoTo(DialogueComponent& Dialogue, DialogueResource& Shown, u32 Line) {
    Dialogue.Line = Line < Dialogue.Lines.size() ? Line : 0u;
    Dialogue.LineSec = 0.0f;
    ++Shown.LinePlays;
}

void ApplyActions(UpdateDialogueWorld& World, DialogueComponent& Dialogue, DialogueResource& Shown) {
    for (const gameplay::UiActionMessage& Message : World.ReadMessages<gameplay::UiActionMessage>()) {
        const DialogueLine& Line = Dialogue.Lines[Dialogue.Line];
        const bool Finished = Dialogue.LineSec >= Line.RevealSec;
        if (Message.Action == ContinueAction && !Finished) {
            Dialogue.LineSec = Line.RevealSec;
        } else if (Message.Action == ContinueAction && Line.Choices.empty()) {
            GoTo(Dialogue, Shown, Line.Next);
        } else if (Message.Action == AnswerAction && Finished && Message.Item && *Message.Item < Line.Choices.size()) {
            GoTo(Dialogue, Shown, Line.Choices[*Message.Item].Next);
        }
    }
}

void UpdateDialogue(UpdateDialogueWorld& World) {
    DialogueResource& Shown = World.GetResource<DialogueResource>();
    const world::EntityId Entity = World.Find<DialogueComponent>();
    if (!Entity.IsValid() || World.Get<DialogueComponent>(Entity).Lines.empty()) {
        return;
    }
    DialogueComponent& Dialogue = World.Get<DialogueComponent>(Entity);
    if (World.GetResource<UiPagesResource>().Title != DialoguePage) {
        Dialogue.Line = 0;
        Dialogue.LineSec = 0.0f;
        return;
    }
    Dialogue.LineSec += World.GetResource<world::FixedTime>().DeltaSec;
    ApplyActions(World, Dialogue, Shown);
    const DialogueLine& Line = Dialogue.Lines[Dialogue.Line];
    const bool Finished = Dialogue.LineSec >= Line.RevealSec;
    Shown.SpeakerKey = std::format("speaker.{}", Line.Speaker.GetText());
    Shown.Portrait = std::format("game://ui/ui_showcase/pixel/{}", Line.Speaker.GetText());
    Shown.TextKey = Line.Text.GetText();
    Shown.VisibleRatio = Line.RevealSec > 0.0f ? std::min(Dialogue.LineSec / Line.RevealSec, 1.0f) : 1.0f;
    Shown.Waiting = Finished && Line.Choices.empty();
    Shown.Choices.clear();
    if (Finished) {
        for (const DialogueChoice& Choice : Line.Choices) {
            Shown.Choices.push_back(DialogueChoiceItem{.Key = std::string(Choice.Text.GetText())});
        }
    }
}

}  // namespace

const core::TypeDescriptor& DialogueChoice::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DialogueChoice>("UI showcase: an answer the player can give")
            .Field("Text", &DialogueChoice::Text)
            .Describe("A string-table key")
            .Field("Next", &DialogueChoice::Next)
            .Describe("The line it leads to")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DialogueLine::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DialogueLine>("UI showcase: a line of a talk")
                                                       .Field("Speaker", &DialogueLine::Speaker)
                                                       .Describe("Its text is the key speaker.<Speaker>")
                                                       .Field("Text", &DialogueLine::Text)
                                                       .Describe("A string-table key")
                                                       .Field("RevealSec", &DialogueLine::RevealSec)
                                                       .Describe("How long the letters take")
                                                       .Field("Next", &DialogueLine::Next)
                                                       .Describe("The line that follows; not used with choices")
                                                       .Field("Choices", &DialogueLine::Choices)
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DialogueComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<DialogueComponent>("UI showcase: a talk")
                                                       .Field("Lines", &DialogueComponent::Lines)
                                                       .Field("Line", &DialogueComponent::Line)
                                                       .Field("LineSec", &DialogueComponent::LineSec)
                                                       .Describe("Since the line began")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& DialogueChoiceItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DialogueChoiceItem>("UI showcase: an answer, as the screen shows it")
            .Field("Key", &DialogueChoiceItem::Key)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& DialogueResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DialogueResource>("UI showcase: the talk as its screen shows it")
            .Field("SpeakerKey", &DialogueResource::SpeakerKey)
            .ReadOnly()
            .Field("Portrait", &DialogueResource::Portrait)
            .ReadOnly()
            .Field("TextKey", &DialogueResource::TextKey)
            .ReadOnly()
            .Field("VisibleRatio", &DialogueResource::VisibleRatio)
            .ReadOnly()
            .Field("Waiting", &DialogueResource::Waiting)
            .Describe("For a click")
            .ReadOnly()
            .Field("Choices", &DialogueResource::Choices)
            .ReadOnly()
            .Field("LinePlays", &DialogueResource::LinePlays)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void RegisterDialogueComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DialogueComponent>();
    Components.RegisterGameResource<DialogueResource>();
    Components.RegisterUiAction(ContinueAction.GetText());
    Components.RegisterUiAction(AnswerAction.GetText());
}

void RegisterDialogueSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.Add(
        {.Name = "showcase.update_dialogue", .Stage = world::SystemStage::Gameplay, .After = {"showcase.turn_page"}},
        UpdateDialogue
    );
}

}  // namespace plana::games::showcase
