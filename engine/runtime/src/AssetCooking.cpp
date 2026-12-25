#include "plana/runtime/AssetCooking.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <system_error>
#include <utility>

#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

namespace plana::runtime {

namespace {

constexpr std::chrono::minutes CookTimeLimit{10};
constexpr std::string_view MaterialSuffix = ".material.json";
constexpr std::array<std::string_view, 9> ImageAndVideoExtensions =
    {".png", ".jpg", ".jpeg", ".tga", ".hdr", ".mp4", ".mov", ".webm", ".mkv"};
constexpr std::array<std::string_view, 3> SoundExtensions = {".wav", ".mp3", ".flac"};

[[nodiscard]] std::string LowerExtension(std::string_view Path) {
    return core::ToLowerAscii(platform::PathToUtf8(platform::Utf8ToPath(Path).extension()));
}

[[nodiscard]] std::string DecodeUri(std::string_view Uri) {
    std::string Decoded;
    for (usize Index = 0; Index < Uri.size(); ++Index) {
        u8 Byte = 0;
        if (Uri[Index] == '%' && Index + 2u < Uri.size()) {
            const char* const Digits = Uri.data() + Index + 1u;
            const std::from_chars_result Read = std::from_chars(Digits, Digits + 2, Byte, 16);
            if (Read.ec == std::errc{} && Read.ptr == Digits + 2) {
                Decoded.push_back(static_cast<char>(Byte));
                Index += 2u;
                continue;
            }
        }
        Decoded.push_back(Uri[Index]);
    }
    return Decoded;
}

[[nodiscard]] std::filesystem::path FileBesideThisProgram(std::string_view FileName) {
    return platform::Utf8ToPath(platform::GetCurrentExecutablePath()).parent_path() / platform::Utf8ToPath(FileName);
}

}  // namespace

std::optional<std::string> FindGameCookKey(std::string_view ContentPath) {
    if (ContentPath.starts_with("local/") || ContentPath.starts_with("cooked/")) {
        return std::nullopt;
    }
    for (const std::string_view Suffix : {MaterialSuffix, core::WaterFlowFileSuffix, core::SeaShoreFileSuffix}) {
        if (ContentPath.ends_with(Suffix)) {
            return std::format("game://{}", ContentPath.substr(0, ContentPath.size() - Suffix.size()));
        }
    }
    const std::string Extension = LowerExtension(ContentPath);
    if (std::ranges::contains(SoundExtensions, Extension)) {
        return std::format("game://{}", ContentPath);
    }
    if (std::ranges::contains(ModelExtensions, Extension) ||
        std::ranges::contains(ImageAndVideoExtensions, Extension)) {
        return std::format("game://{}", ContentPath.substr(0, ContentPath.size() - Extension.size()));
    }
    return std::nullopt;
}

core::Result<EngineCookKeys> ReadEngineCookKeys() {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(FileBesideThisProgram("engine_cook_keys.json"));
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    const core::Result<core::Json> Parsed = core::Json::Parse(core::AsText(*Bytes));
    if (!Parsed) {
        return core::Fail(Parsed.error().WithContext("engine_cook_keys.json"));
    }
    EngineCookKeys Keys;
    for (const auto& [Source, Key] : Parsed->Members()) {
        if (const std::string* const Text = Key.AsString()) {
            Keys.emplace(Source, *Text);
        }
    }
    return Keys;
}

core::Result<std::vector<std::string>> ListGltfFiles(const std::filesystem::path& Gltf) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Gltf);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    const core::Result<core::Json> Parsed = core::Json::Parse(core::AsText(*Bytes));
    if (!Parsed) {
        return core::Fail(Parsed.error().WithContext("the .gltf is not JSON"));
    }
    if (!Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "the .gltf is not a JSON object");
    }
    std::vector<std::string> Files;
    for (const std::string_view List : {std::string_view("buffers"), std::string_view("images")}) {
        const core::Json* const Items = Parsed->Find(List);
        if (Items == nullptr || !Items->IsArray()) {
            continue;
        }
        for (const core::Json& Item : Items->Elements()) {
            const core::Json* const Uri = Item.Find("uri");
            const std::string* const UriText = Uri != nullptr ? Uri->AsString() : nullptr;
            if (UriText == nullptr || UriText->starts_with("data:")) {
                continue;
            }
            std::string File = DecodeUri(*UriText);
            if (!std::ranges::contains(Files, File)) {
                Files.push_back(std::move(File));
            }
        }
    }
    return Files;
}

std::filesystem::path FindCooker() {
#if defined(_WIN32)
    constexpr std::string_view CookerFileName = "plana_cooker.exe";
#else
    constexpr std::string_view CookerFileName = "plana_cooker";
#endif
    return FileBesideThisProgram(CookerFileName);
}

CookProcess::CookProcess(std::unique_ptr<platform::ChildProcess> InProcess, std::string_view InKey)
    : Process(std::move(InProcess))
    , Key(InKey)
    , Deadline(std::chrono::steady_clock::now() + CookTimeLimit) {}

CookProcess::CookProcess(CookProcess&&) noexcept = default;
CookProcess& CookProcess::operator=(CookProcess&&) noexcept = default;
CookProcess::~CookProcess() = default;

core::Result<CookProcess> CookProcess::Start(
    const std::filesystem::path& Source,
    const std::filesystem::path& CookedDirectory,
    std::string_view Key
) {
    return StartCooker(
        {
            "--input",
            platform::PathToUtf8(Source),
            "--output",
            platform::PathToUtf8(CookedDirectory),
            "--prefix",
            std::string(Key),
            "--json",
        },
        Key
    );
}

core::Result<CookProcess> CookProcess::StartFbxTextureList(const std::filesystem::path& Fbx) {
    const std::string File = platform::PathToUtf8(Fbx);
    return StartCooker({"--input", File, "--list-textures"}, File);
}

core::Result<CookProcess> CookProcess::StartCooker(std::vector<std::string> Arguments, std::string_view Key) {
    const std::filesystem::path Cooker = FindCooker();
    std::error_code Error;
    if (!std::filesystem::is_regular_file(Cooker, Error)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "plana_cooker is not beside this program ({}); build it (PLANA_BUILD_COOKER) to cook assets",
                platform::PathToUtf8(Cooker)
            )
        );
    }
    auto Process = std::make_unique<platform::ChildProcess>();
    const platform::ProcessLaunchRequest Launch{
        .ExecutablePath = platform::PathToUtf8(Cooker),
        .Arguments = std::move(Arguments),
    };
    if (core::Result<void> Started = Process->Start(Launch, {}); !Started) {
        return core::Fail(std::move(Started).error().WithContext("plana_cooker did not start"));
    }
    Process->CloseInput();
    return CookProcess(std::move(Process), Key);
}

std::optional<core::Result<core::Json>> CookProcess::TryGetReport() {
    const std::optional<i32> ExitCode = Process->GetExitCode();
    if (!ExitCode.has_value()) {
        if (std::chrono::steady_clock::now() <= Deadline) {
            return std::nullopt;
        }
        Process->Terminate();
        return core::Fail(core::ErrorCode::IoFailed, "plana_cooker took over 10 minutes and was stopped");
    }
    std::string Output;
    for (const std::string& Line : Process->TakeOutputLines()) {
        Output += Line;
        Output += '\n';
    }
    const std::vector<std::string> ErrorLines = Process->TakeErrorLines();
    if (*ExitCode != 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "plana_cooker could not cook it (exit code {}): {}",
                *ExitCode,
                ErrorLines.empty() ? std::string("no error output") : ErrorLines.back()
            )
        );
    }
    core::Result<core::Json> Report = core::Json::Parse(Output);
    if (!Report) {
        return core::Fail(std::move(Report).error().WithContext("plana_cooker's report is not JSON"));
    }
    for (const core::Json& Warning : std::as_const(*Report)["warnings"].Elements()) {
        PLANA_LOG_WARN("Cooking '{}': {}", Key, Warning.AsString() != nullptr ? *Warning.AsString() : std::string());
    }
    return Report;
}

}  // namespace plana::runtime
