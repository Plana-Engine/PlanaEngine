#pragma once

// Pictures of files for the Editor's tiles. A process of its own renders each one, the picture is saved under the
// capture folder by what the file held, and it is shown from a texture of the shell.

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Timer.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"
#include "plana/rhi/Device.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

class EditorShell;

// The name of a prefab, scene or particle effect file without its folder and type, such as "crate".
[[nodiscard]] std::string DescribeFileName(std::string_view Path);

// How the picture of one file is made: a process opens Scene and runs Command, which writes the picture.
struct ThumbnailSource {
    // Tells the files of a cache apart; ends in the file's path.
    std::string Name;
    // Of what the file holds, so a changed file gets a new picture; nothing when it has no picture.
    std::optional<u64> ContentHash;
    std::string Scene;
    std::string Command;
    // Its parameters without path.
    core::Json Params = core::Json::MakeObject();
    // The program of another game, which finds its own content; empty for this Editor's.
    std::string OtherExecutable;
};

struct ThumbnailSize {
    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
};

// What a tile shows: the shell texture's name, or the mark until there is one: "?" waits, "..." is being rendered,
// "!" could not be.
struct ShownThumbnail {
    std::string Texture;
    std::string Mark;
};

class ThumbnailCache {
public:
    // ExecutablePath: the program that renders; empty for the running one.
    ThumbnailCache(
        runtime::Runtime& InRuntime,
        rhi::SamplerHandle InSampler,
        std::string ExecutablePath,
        ThumbnailSize InSize
    );
    ~ThumbnailCache();

    ThumbnailCache(const ThumbnailCache&) = delete;
    ThumbnailCache& operator=(const ThumbnailCache&) = delete;

    // Adds a file, or takes what it holds now: it shows its old picture until the new one is rendered.
    void SetSource(ThumbnailSource Source);
    // Forgets every other file.
    void KeepOnly(std::span<const std::string> Names);
    // Renders again what could not be rendered, for a person who removed the cause.
    void RetryFailed();
    // Loads the saved pictures of the files named Wanted and, when it may, renders the first one that has none; one at
    // a time.
    void Update(std::span<const std::string> Wanted, bool MayRender = true);
    [[nodiscard]] ShownThumbnail Show(const std::string& Name, EditorShell& Shell) const;
    [[nodiscard]] std::optional<u64> FindContentHash(const std::string& Name) const;
    [[nodiscard]] usize CountReady() const noexcept;
    [[nodiscard]] const std::string& GetExecutablePath() const noexcept {
        return Executable;
    }

private:
    // New: not looked for among the saved pictures yet.
    enum class PictureState : u8 { New, Missing, Rendering, Ready, Failed };
    struct Picture {
        ThumbnailSource Source;
        PictureState State = PictureState::New;
        bool Rendered = false;
        std::string ImagePath;
        rhi::TextureHandle Texture{};
        u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
    };

    // False while the process still renders.
    [[nodiscard]] bool FinishRender();
    void LoadSaved(Picture& Entry);
    void StartRender(Picture& Entry);
    [[nodiscard]] bool Upload(Picture& Entry, const std::string& ImagePath);
    void Release(Picture& Entry);

    runtime::Runtime& Engine;
    rhi::SamplerHandle Sampler{};
    std::string Executable;
    ThumbnailSize Size;
    std::map<std::string, Picture, std::less<>> Pictures;
    std::unique_ptr<platform::ChildProcess> RenderProcess;
    core::Timer RenderTimer;
    std::string RenderingName;
    std::string RenderingImagePath;
};

}  // namespace plana::editor
