#include "plana/runtime/GameLibrary.h"

#include <format>
#include <optional>
#include <system_error>
#include <utility>

#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/platform/SharedLibrary.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

// One folder per copy, <bin>/game_libraries/<process>_<number>/, holding the DLL and its PDB under their built names,
// which is where debuggers look for the PDB.
struct GameLibrary::LoadedCopy {
    LoadedCopy() = default;
    LoadedCopy(const LoadedCopy&) = delete;
    LoadedCopy& operator=(const LoadedCopy&) = delete;
    LoadedCopy(LoadedCopy&&) = delete;
    LoadedCopy& operator=(LoadedCopy&&) = delete;
    ~LoadedCopy() {
        Module.reset();
        Library.reset();
        std::error_code Ignored;
        std::filesystem::remove_all(Folder, Ignored);
    }

    std::filesystem::path Folder;
    std::optional<platform::SharedLibrary> Library;
    std::unique_ptr<gameplay::IGameModule> Module;
};

namespace {

// Removes the copies a crashed engine left behind. The DLL of a running one cannot be deleted on Windows; on Linux a
// deleted library stays loaded.
void RemoveLeftoverCopies(const std::filesystem::path& CopiesFolder, const std::filesystem::path& FileName) {
    std::error_code Ignored;
    for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(CopiesFolder, Ignored)) {
        if (std::filesystem::remove(Entry.path() / FileName, Ignored)) {
            std::filesystem::remove_all(Entry.path(), Ignored);
        }
    }
}

}  // namespace

core::Result<std::unique_ptr<GameLibrary::LoadedCopy>> GameLibrary::LoadCopy(const std::filesystem::path& BuiltFile) {
    static u32 NextCopyNumber = 0;
    const std::filesystem::path CopiesFolder = BuiltFile.parent_path() / "game_libraries";
    auto Copy = std::make_unique<LoadedCopy>();
    Copy->Folder = CopiesFolder / std::format("{}_{}", platform::GetCurrentProcessIdentifier(), NextCopyNumber++);
    std::error_code Error;
    std::filesystem::create_directories(Copy->Folder, Error);
    const std::filesystem::path CopiedFile = Copy->Folder / BuiltFile.filename();
    std::filesystem::copy_file(BuiltFile, CopiedFile, std::filesystem::copy_options::overwrite_existing, Error);
    if (Error) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format(
                "game library '{}' cannot be copied to '{}' (error {})",
                platform::PathToUtf8(BuiltFile),
                platform::PathToUtf8(Copy->Folder),
                Error.value()
            )
        );
    }
    std::filesystem::path Symbols = BuiltFile;
    Symbols.replace_extension(".pdb");
    std::error_code NoSymbols;
    std::filesystem::copy_file(Symbols, Copy->Folder / Symbols.filename(), NoSymbols);

    core::Result<platform::SharedLibrary> Library = platform::SharedLibrary::Load(CopiedFile);
    if (!Library) {
        return core::Fail(std::move(Library).error().WithContext("game library"));
    }
    Copy->Library.emplace(*std::move(Library));
    using CreateGameModule = gameplay::IGameModule*();
    auto* Create = reinterpret_cast<CreateGameModule*>(Copy->Library->FindFunction("PlanaCreateGameModule"));
    if (Create == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is no game library: it has no PlanaCreateGameModule", platform::PathToUtf8(BuiltFile))
        );
    }
    Copy->Module.reset(Create());
    return Copy;
}

core::Result<GameLibrary> GameLibrary::Load(std::string_view FileName) {
    std::filesystem::path BuiltFile =
        platform::Utf8ToPath(platform::GetCurrentExecutablePath()).parent_path() / platform::Utf8ToPath(FileName);
    RemoveLeftoverCopies(BuiltFile.parent_path() / "game_libraries", BuiltFile.filename());
    core::Result<std::unique_ptr<LoadedCopy>> Loaded = LoadCopy(BuiltFile);
    if (!Loaded) {
        return core::Fail(std::move(Loaded).error());
    }
    return GameLibrary(std::move(BuiltFile), *std::move(Loaded));
}

GameLibrary::GameLibrary(std::filesystem::path InBuiltFile, std::unique_ptr<LoadedCopy> InCurrent)
    : BuiltFile(std::move(InBuiltFile))
    , Current(std::move(InCurrent)) {}

GameLibrary::GameLibrary(GameLibrary&&) noexcept = default;
GameLibrary::~GameLibrary() = default;

gameplay::IGameModule& GameLibrary::GetModule() const noexcept {
    return *Current->Module;
}

core::Result<std::vector<std::string>> GameLibrary::Reload(Runtime& Engine) {
    core::Result<std::unique_ptr<LoadedCopy>> Next = LoadCopy(BuiltFile);
    if (!Next) {
        return core::Fail(std::move(Next).error());
    }
    core::Result<std::vector<std::string>> Dropped = Engine.SwapGameModule((*Next)->Module.get());
    // A swap refused before it began leaves the runtime on the old module; only the copy not in use is unloaded.
    if (Engine.TryGetGameModule() == (*Next)->Module.get()) {
        Current.swap(*Next);
    }
    return Dropped;
}

}  // namespace plana::runtime
