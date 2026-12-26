#include "ShaderCache.h"

#include <algorithm>
#include <format>
#include <ranges>
#include <span>
#include <utility>

#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileUtility.h"

namespace plana::rhi::shader_cache {

namespace {

constexpr u32 FormatVersion = 1;
constexpr u32 FileMagic = 0x43534C50u;

struct FileHeader {
    u32 Magic = FileMagic;
    u32 Version = FormatVersion;
    u32 JsonBytes = 0;
    u32 SpirvWordCount = 0;
};

[[nodiscard]] std::optional<Entry> ParseEntry(std::span<const u8> Bytes) {
    const std::optional<FileHeader> Header = core::ReadPod<FileHeader>(Bytes);
    if (!Header || Header->Magic != FileMagic || Header->Version != FormatVersion) {
        return std::nullopt;
    }
    const usize JsonOffset = sizeof(FileHeader);
    if (Bytes.size() - JsonOffset < Header->JsonBytes) {
        return std::nullopt;
    }
    const core::Result<core::Json> Root = core::Json::Parse(core::AsText(Bytes.subspan(JsonOffset, Header->JsonBytes)));
    if (!Root) {
        return std::nullopt;
    }

    Entry Parsed;
    const usize SpirvOffset = JsonOffset + Header->JsonBytes;
    if (Bytes.size() - SpirvOffset != static_cast<usize>(Header->SpirvWordCount) * sizeof(u32) ||
        !core::ReadPodArray(Bytes.subspan(SpirvOffset), Parsed.SpirvWords)) {
        return std::nullopt;
    }

    core::Json ReflectionJson;
    core::JsonObjectReader Reader(*Root, "shader_cache");
    Reader.ReadArray("sources", Parsed.Sources, [](core::JsonObjectReader& Item, SourceFile& Out) {
        Item.ReadRequired("path", Out.Path);
        Item.ReadRequired("hash", Out.ContentHash);
    });
    Reader.Read("reflection", ReflectionJson);
    if (!Reader.Finish()) {
        return std::nullopt;
    }
    core::Result<ShaderReflection> Reflection = ShaderReflection::FromJson(ReflectionJson);
    if (!Reflection) {
        return std::nullopt;
    }
    Parsed.Reflection = std::move(*Reflection);
    return Parsed;
}

}  // namespace

u64 HashText(std::string_view Text) noexcept {
    return core::HashString64(Text);
}

std::filesystem::path EntryPath(
    const std::filesystem::path& Directory,
    const ShaderCompileOptions& Options,
    std::string_view SlangBuildTag
) {
    std::string Key = std::format(
        "{}\n{}\n{}\n{}\n{}\n{}\n",
        SlangBuildTag,
        Options.ModuleName,
        Options.SourcePath,
        Options.EntryPoint,
        core::EnumName(Options.Stage),
        Options.SourcePath.empty() ? std::to_string(HashText(Options.SourceCode)) : std::string{}
    );
    for (const std::string& SearchPath : Options.SearchPaths) {
        Key += SearchPath;
        Key += '\n';
    }
    return Directory / std::format("{:016x}.shader", HashText(Key));
}

const core::Result<SourceText>& SourceTexts::Read(const std::string& Path) {
    const std::scoped_lock Lock(Mutex);
    if (const auto Known = Texts.find(Path); Known != Texts.end()) {
        return Known->second;
    }
    core::Result<std::string> Content = platform::ReadFileText(platform::Utf8ToPath(Path));
    if (!Content) {
        return Texts.emplace(Path, core::Fail(std::move(Content).error())).first->second;
    }
    const u64 Hash = HashText(*Content);
    return Texts.emplace(Path, SourceText{.Content = std::move(*Content), .Hash = Hash}).first->second;
}

std::optional<Entry> Load(const std::filesystem::path& Path) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Path);
    if (!Bytes) {
        return std::nullopt;
    }
    return ParseEntry(*Bytes);
}

bool IsCurrent(const Entry& Value, const SourceFile& MainSource, SourceTexts& Files) {
    if (Value.Sources.empty() || Value.Sources.front() != MainSource) {
        return false;
    }
    return std::ranges::all_of(Value.Sources | std::views::drop(1), [&Files](const SourceFile& Source) {
        const core::Result<SourceText>& Current = Files.Read(Source.Path);
        return Current && Current->Hash == Source.ContentHash;
    });
}

core::Result<void> Store(const std::filesystem::path& Path, const Entry& Value) {
    core::Json Sources = core::Json::MakeArray();
    for (const SourceFile& Source : Value.Sources) {
        Sources.PushBack({{"path", Source.Path}, {"hash", Source.ContentHash}});
    }
    const std::string JsonText =
        core::ToCompactJsonText(core::Json{{"sources", Sources}, {"reflection", Value.Reflection.ToJson()}});

    const FileHeader Header{
        .JsonBytes = static_cast<u32>(JsonText.size()),
        .SpirvWordCount = static_cast<u32>(Value.SpirvWords.size()),
    };
    std::vector<u8> Bytes;
    Bytes.reserve(sizeof(FileHeader) + JsonText.size() + (Value.SpirvWords.size() * sizeof(u32)));
    const std::span<const u8> HeaderBytes = core::BytesOf(Header);
    const std::span<const u8> SpirvBytes = core::BytesOfArray(Value.SpirvWords);
    Bytes.insert(Bytes.end(), HeaderBytes.begin(), HeaderBytes.end());
    const std::span<const u8> JsonBytes = core::TextBytes(JsonText);
    Bytes.insert(Bytes.end(), JsonBytes.begin(), JsonBytes.end());
    Bytes.insert(Bytes.end(), SpirvBytes.begin(), SpirvBytes.end());
    return platform::WriteFileAtomic(Path, Bytes);
}

}  // namespace plana::rhi::shader_cache
