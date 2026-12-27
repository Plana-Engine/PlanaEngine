#pragma once

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"

namespace plana::platform {
class FileWatcher;
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::particles {
class ParticleSimulation;
}  // namespace plana::particles

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::runtime {

struct RuntimeConfig;

// A particle effect file's JSON as it plays now, with the changes that are not saved yet.
struct ParticleEffectState {
    core::Json Root;
    bool Unsaved = false;
    std::vector<std::string> HiddenEmitters;
};

// Any effect file can be changed live: every place that plays it shows the change at once, and only Save writes it.
class ParticleEffectEdits {
public:
    struct Services {
        const RuntimeConfig& Config;
        platform::VirtualFileSystem& Vfs;
        platform::FileWatcher& Watcher;
        particles::ParticleSimulation& Particles;
        world::World& ActiveWorld;
        const std::string& OpenScenePath;
    };
    explicit ParticleEffectEdits(const Services& InServices)
        : Uses(InServices) {}

    [[nodiscard]] core::Result<ParticleEffectState> Read(std::string_view Path) const;
    [[nodiscard]] core::Result<void> Edit(std::string_view Path, const core::Json& Root);
    // The patch is keyed by emitter name and module type, as KeyByName gives it.
    [[nodiscard]] core::Result<void> Patch(std::string_view Path, const core::Json& Changes);
    // Takes back the edit that turned Before into After, keeping what was changed since.
    [[nodiscard]] core::Result<void> Revert(std::string_view Path, const core::Json& Before, const core::Json& After);
    [[nodiscard]] core::Result<void> Save(std::string_view Path, std::string_view TargetPath);
    // Writes a new effect file that holds one emitter with its starting values.
    [[nodiscard]] core::Result<void> Create(std::string_view Path);
    // Drops the unsaved changes and plays the file again.
    [[nodiscard]] core::Result<void> Reset(std::string_view Path);
    // Drops the unsaved changes without reading the file.
    void Forget(std::string_view Path);
    // The file changed on disk. Refused while it has other unsaved changes here.
    [[nodiscard]] core::Result<void> ReloadFile(std::string_view Path, const core::Json& Root);

    [[nodiscard]] std::vector<std::string> ListUnsaved() const;
    // File path -> the effect as edited, and back; gives what could not be edited again.
    [[nodiscard]] core::Json DescribeUnsaved() const;
    [[nodiscard]] std::vector<std::string> RestoreUnsaved(const core::Json& Effects);

    [[nodiscard]] core::Result<void> HideEmitters(std::string_view Path, const std::vector<std::string>& Names);
    // Every effect in the world plays from its start again.
    void RestartAll();

    [[nodiscard]] static core::Json DescribeValues();
    [[nodiscard]] static core::Json KeyByName(const core::Json& Root);

private:
    // An effect file open for editing: how it plays now, and the file it is saved over.
    struct OpenEffect {
        core::Json Root;
        core::Json FileRoot;
        std::string FileText;
        std::set<std::string, std::less<>> HiddenEmitters;

        [[nodiscard]] bool IsUnsaved() const {
            return !(Root == FileRoot);
        }
    };

    [[nodiscard]] core::Result<core::Json> ReadFile(std::string_view Path, std::string& OutText) const;
    [[nodiscard]] core::Result<OpenEffect*> Open(std::string_view Path);
    [[nodiscard]] core::Result<void> Show(std::string_view Path, const OpenEffect& Effect);
    [[nodiscard]] core::Result<void> TakeFile(std::string_view Path, const core::Json& Root);
    void PlayOpenEffectAsItEnds(std::string_view Path);

    Services Uses;
    std::map<std::string, OpenEffect, std::less<>> OpenEffects;
};

}  // namespace plana::runtime
