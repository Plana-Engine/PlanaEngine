#include "ThumbnailCache.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

#include "EditorShell.h"
#include "EntityRows.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/editor/SceneHandoff.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

constexpr std::string_view ThumbnailFolder = "capture/thumbnails";
// A render that hangs must not keep the pictures after it from being made.
constexpr f64 LongestRenderMs = 180'000.0;

// How the saved pictures of a file start, whatever the file held.
[[nodiscard]] std::string PicturePrefix(std::string_view Name) {
    return std::format("{}-{:08x}-", DescribeFileName(Name), core::HashString64(Name) & 0xFFFFFFFFULL);
}

// The saved pictures of what the file named Name held before.
[[nodiscard]] std::vector<std::filesystem::path> ListOlderPictures(
    const std::filesystem::path& ImagePath,
    std::string_view Name
) {
    std::vector<std::filesystem::path> Older;
    const std::string Prefix = PicturePrefix(Name);
    std::error_code Error;
    for (const std::filesystem::directory_entry& Entry :
         std::filesystem::directory_iterator(ImagePath.parent_path(), Error)) {
        if (platform::PathToUtf8(Entry.path().filename()).starts_with(Prefix) && Entry.path() != ImagePath) {
            Older.push_back(Entry.path());
        }
    }
    return Older;
}

}  // namespace

std::string DescribeFileName(std::string_view Path) {
    std::string_view Name = FileName(Path);
    for (const std::string_view Suffix : {core::PrefabFileSuffix, SceneFileSuffix, core::ParticleEffectFileSuffix}) {
        if (Name.ends_with(Suffix)) {
            Name.remove_suffix(Suffix.size());
        }
    }
    return std::string(Name);
}

ThumbnailCache::ThumbnailCache(
    runtime::Runtime& InRuntime,
    rhi::SamplerHandle InSampler,
    std::string ExecutablePath,
    ThumbnailSize InSize
)
    : Engine(InRuntime)
    , Sampler(InSampler)
    , Executable(ExecutablePath.empty() ? platform::GetCurrentExecutablePath() : std::move(ExecutablePath))
    , Size(InSize) {}

ThumbnailCache::~ThumbnailCache() {
    RenderProcess.reset();
    for (auto& [Name, Entry] : Pictures) {
        Release(Entry);
    }
}

void ThumbnailCache::SetSource(ThumbnailSource Source) {
    Picture& Entry = Pictures[Source.Name];
    const std::string ImagePath = Source.ContentHash.has_value()
        ? Engine.GetVfs().ResolveMountedWritePath(
              std::format("{}/{}{:016x}.png", ThumbnailFolder, PicturePrefix(Source.Name), *Source.ContentHash)
          )
        : std::string();
    if (ImagePath.empty()) {
        Release(Entry);
        Entry.State = PictureState::Failed;
    } else if (ImagePath != Entry.ImagePath) {
        Entry.State = PictureState::New;
        Entry.Rendered = false;
    }
    Entry.ImagePath = ImagePath;
    Entry.Source = std::move(Source);
}

void ThumbnailCache::KeepOnly(std::span<const std::string> Names) {
    std::erase_if(Pictures, [&](auto& Item) {
        const bool Forgotten = !std::ranges::contains(Names, Item.first);
        if (Forgotten) {
            Release(Item.second);
        }
        return Forgotten;
    });
}

void ThumbnailCache::RetryFailed() {
    for (auto& [Name, Entry] : Pictures) {
        if (Entry.State == PictureState::Failed && !Entry.ImagePath.empty()) {
            Entry.State = PictureState::New;
            Entry.Rendered = false;
        }
    }
}

void ThumbnailCache::Update(std::span<const std::string> Wanted) {
    bool Free = FinishRender();
    for (const std::string& Name : Wanted) {
        const auto Found = Pictures.find(Name);
        if (Found == Pictures.end()) {
            continue;
        }
        if (Found->second.State == PictureState::New) {
            LoadSaved(Found->second);
        }
        if (Free && Found->second.State == PictureState::Missing) {
            StartRender(Found->second);
            Free = RenderProcess == nullptr;
        }
    }
}

bool ThumbnailCache::FinishRender() {
    if (RenderProcess == nullptr) {
        return true;
    }
    const std::optional<i32> ExitCode = RenderProcess->GetExitCode();
    const bool Hangs = !ExitCode.has_value() && RenderTimer.ElapsedMs() > LongestRenderMs;
    if (!ExitCode.has_value() && !Hangs) {
        return false;
    }
    const std::vector<std::string> ErrorLines = RenderProcess->TakeErrorLines();
    RenderProcess.reset();
    const auto Found = Pictures.find(RenderingName);
    // A file that changed meanwhile has another picture to render.
    if (Found == Pictures.end() || Found->second.ImagePath != RenderingImagePath) {
        return true;
    }
    std::error_code Error;
    if (ExitCode == 0 && std::filesystem::exists(platform::Utf8ToPath(RenderingImagePath), Error)) {
        for (const std::filesystem::path& Older :
             ListOlderPictures(platform::Utf8ToPath(RenderingImagePath), RenderingName)) {
            std::filesystem::remove(Older, Error);
        }
        Found->second.State = PictureState::New;
        return true;
    }
    Found->second.State = PictureState::Failed;
    PLANA_LOG_WARN(
        "Thumbnail of '{}' was not rendered ({}): {}",
        RenderingName,
        Hangs ? std::string("it took too long") : std::format("exit code {}", *ExitCode),
        ErrorLines.empty() ? std::string("no error output") : ErrorLines.back()
    );
    return true;
}

void ThumbnailCache::LoadSaved(Picture& Entry) {
    const std::filesystem::path ImagePath = platform::Utf8ToPath(Entry.ImagePath);
    std::error_code Error;
    if (std::filesystem::exists(ImagePath, Error)) {
        const bool Shown = Upload(Entry, Entry.ImagePath);
        // One left half written by an Editor that was stopped is made again.
        const bool Again = !Shown && !Entry.Rendered && std::filesystem::remove(ImagePath, Error);
        Entry.State = Shown ? PictureState::Ready : Again ? PictureState::Missing : PictureState::Failed;
        return;
    }
    Entry.State = PictureState::Missing;
    if (Entry.Texture.IsValid()) {
        return;
    }
    if (const auto Older = ListOlderPictures(ImagePath, Entry.Source.Name);
        !Older.empty() && !Upload(Entry, platform::PathToUtf8(Older.front()))) {
        PLANA_LOG_WARN("The old thumbnail of '{}' cannot be shown", Entry.Source.Name);
    }
}

void ThumbnailCache::StartRender(Picture& Entry) {
    const std::filesystem::path ImagePath = platform::Utf8ToPath(Entry.ImagePath);
    std::error_code DirectoryError;
    std::filesystem::create_directories(ImagePath.parent_path(), DirectoryError);

    const ThumbnailSource& Source = Entry.Source;
    core::Json Params = Source.Params;
    Params["path"] = "capture/" + platform::PathToUtf8(ImagePath.filename());
    const core::Json Request{{"jsonrpc", "2.0"}, {"id", 1}, {"method", Source.Command}, {"params", std::move(Params)}};
    const bool OtherGame = !Source.OtherExecutable.empty();
    platform::ProcessLaunchRequest Launch{
        .ExecutablePath = OtherGame ? Source.OtherExecutable : Executable,
        .Arguments = {
            "--render",
            "--no-validation",
            "--no-hot-reload",
            "--scene",
            Source.Scene,
            "--width",
            std::to_string(Size.WidthPixels),
            "--height",
            std::to_string(Size.HeightPixels),
            "--capture-dir",
            platform::PathToUtf8(ImagePath.parent_path()),
            "--rpc",
            core::ToCompactJsonText(Request),
        },
    };
    const runtime::RuntimeConfig& Config = Engine.GetConfig();
    if (!Config.ContentRootDirectory.empty()) {
        Launch.Arguments.insert(Launch.Arguments.end(), {"--content-root", Config.ContentRootDirectory});
    }
    if (!Config.GameContentRootDirectory.empty() && !OtherGame) {
        Launch.Arguments.insert(Launch.Arguments.end(), {"--game-content-root", Config.GameContentRootDirectory});
    }
    RenderProcess = std::make_unique<platform::ChildProcess>();
    if (const core::Result<void> Started = RenderProcess->Start(Launch, {}); !Started) {
        PLANA_LOG_WARN("Cannot start the thumbnail render for '{}': {}", Source.Name, Started.error().Message);
        RenderProcess.reset();
        Entry.State = PictureState::Failed;
        return;
    }
    RenderProcess->CloseInput();
    Entry.State = PictureState::Rendering;
    Entry.Rendered = true;
    RenderTimer.Reset();
    RenderingName = Source.Name;
    RenderingImagePath = Entry.ImagePath;
}

bool ThumbnailCache::Upload(Picture& Entry, const std::string& ImagePath) {
    render::Renderer* const TargetRenderer = Engine.TryGetRenderer();
    if (TargetRenderer == nullptr || !Sampler.IsValid()) {
        return false;
    }
    const core::Result<render::ImageRgba8> Loaded = render::LoadPng(ImagePath);
    if (!Loaded) {
        PLANA_LOG_WARN("Thumbnail: {}", Loaded.error().Message);
        return false;
    }
    const render::ImageRgba8& Image = *Loaded;
    rhi::Device& Device = TargetRenderer->GetDevice();
    Release(Entry);
    Entry.Texture = Device.CreateTexture(
        rhi::TextureDescription{
            .Width = Image.Width,
            .Height = Image.Height,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "FileThumbnail",
        }
    );
    if (!Entry.Texture.IsValid() ||
        !Device.UploadTextureData(
            Entry.Texture,
            Image.Pixels.data(),
            Image.Pixels.size(),
            rhi::ResourceState::ShaderRead
        )) {
        Release(Entry);
        return false;
    }
    Entry.BindlessIndex = Device.RegisterBindlessTexture(Entry.Texture, Sampler);
    return Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex;
}

void ThumbnailCache::Release(Picture& Entry) {
    render::Renderer* const TargetRenderer = Engine.TryGetRenderer();
    if (TargetRenderer == nullptr) {
        return;
    }
    rhi::Device& Device = TargetRenderer->GetDevice();
    if (Entry.BindlessIndex != rhi::Device::InvalidBindlessIndex) {
        Device.UnregisterBindlessTexture(Entry.BindlessIndex);
        Entry.BindlessIndex = rhi::Device::InvalidBindlessIndex;
    }
    if (Entry.Texture.IsValid()) {
        Device.DestroyTexture(Entry.Texture);
        Entry.Texture = {};
    }
}

ShownThumbnail ThumbnailCache::Show(const std::string& Name, EditorShell& Shell) const {
    const auto Found = Pictures.find(Name);
    if (Found == Pictures.end()) {
        return {.Mark = "?"};
    }
    const Picture& Entry = Found->second;
    if (Entry.BindlessIndex == rhi::Device::InvalidBindlessIndex) {
        return {
            .Mark = Entry.State == PictureState::Rendering ? "..."
                : Entry.State == PictureState::Failed      ? "!"
                                                           : "?"
        };
    }
    ShownThumbnail Shown{.Texture = std::format("thumbnail:{}", Name)};
    Shell.SetTexture(
        core::StringId::FromText(Shown.Texture),
        ui::UiImageInfo{
            .BindlessTextureIndex = Entry.BindlessIndex,
            .SizePixels = core::Vec2{static_cast<f32>(Size.WidthPixels), static_cast<f32>(Size.HeightPixels)},
        }
    );
    return Shown;
}

std::optional<u64> ThumbnailCache::FindContentHash(const std::string& Name) const {
    const auto Found = Pictures.find(Name);
    return Found != Pictures.end() ? Found->second.Source.ContentHash : std::nullopt;
}

usize ThumbnailCache::CountReady() const noexcept {
    return static_cast<usize>(std::ranges::count_if(Pictures, [](const auto& Item) {
        return Item.second.State == PictureState::Ready;
    }));
}

}  // namespace plana::editor
