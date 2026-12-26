#include "plana/agent/UnsavedWork.h"

#include <format>
#include <string_view>

#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

std::string UnsavedWork::Describe() const {
    std::string Text;
    const auto Add = [&Text](std::string Part) {
        Text += (Text.empty() ? "" : "; ") + std::move(Part);
    };
    for (const runtime::UnsavedScene& Scene : Scenes) {
        Add(std::format(
            "changes to {} entities of {}",
            Scene.Edits.GetEntityCount(),
            Scene.Path.empty() ? std::string("the new scene") : Scene.Path
        ));
    }
    const auto AddEach = [&Add](std::string_view Kind, const std::vector<std::string>& Names) {
        for (const std::string& Name : Names) {
            Add(std::format("{} '{}'", Kind, Name));
        }
    };
    AddEach("particle effect", ParticleEffects);
    AddEach("tuning", Tunings);
    AddEach("material", Materials);
    return Text;
}

UnsavedWork FindUnsavedWork(const runtime::Runtime& Source, WorkLostBy Step) {
    UnsavedWork Work;
    for (const runtime::UnsavedScene& Scene : Source.ListUnsavedScenes()) {
        if (Step != WorkLostBy::LeavingOpenScene || Scene.Path == Source.GetLoadedScenePath()) {
            Work.Scenes.push_back(Scene);
        }
    }
    if (Step == WorkLostBy::LeavingOpenScene) {
        return Work;
    }
    Work.ParticleEffects = Source.GetParticleEffectEdits().ListUnsaved();
    if (Step == WorkLostBy::OpeningAnotherScene) {
        return Work;
    }
    for (const world::TuningSlot& Slot : Source.GetWorld().GetTunings()) {
        if (!world::FindUnsavedTuningFields(Source.GetWorld(), Slot).IsEmpty()) {
            Work.Tunings.emplace_back(Slot.Name);
        }
    }
    const core::Json Materials = runtime::CaptureUnsavedMaterials(Source);
    for (const auto& [Path, Look] : Materials.Members()) {
        Work.Materials.push_back(Path);
    }
    return Work;
}

}  // namespace plana::agent
