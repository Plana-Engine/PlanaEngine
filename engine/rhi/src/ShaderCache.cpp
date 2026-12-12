#include "ShaderCache.h"

#include <format>
#include <fstream>
#include <iterator>
#include <span>

#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/ContentHash.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/FileUtility.h"

namespace plana::rhi::shader_cache {

namespace {

// Raise when the file layout or anything ShaderCompiler::Compile passes to Slang changes (target, profile, options),
// so files written by the older code are never read.
constexpr u32 FormatVersion = 1;
constexpr u32 FileMagic = 0x43534C50u;  // "PLSC"

struct FileHeader {
    u32 Magic = FileMagic;
    u32 Version = FormatVersion;
    u32 JsonBytes = 0;
    u32 SpirvWordCount = 0;
};

[[nodiscard]] std::optional<std::vector<u8>> ReadWholeFile(const std::filesystem::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    if (!File.is_open()) {
        return std::nullopt;
    }
    std::vector<u8> Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    if (File.bad()) {
        return std::nullopt;
    }
    return Bytes;
}

[[nodiscard]] std::optional<Entry> ParseEntry(std::span<const u8> Bytes) {
    const std::optional<FileHeader> Header = core::ReadPod<FileHeader>(Bytes);
    if (!Header || Header->Magic != FileMagic || Header->Version != FormatVersion) {
        return std::nullopt;
    }
    const usize JsonOffset = sizeof(FileHeader);
    if (Bytes.size() - JsonOffset < Header->JsonBytes) {
        return std::nullopt;
    }
    const std::optional<core::Json> Root =
        core::Json::Parse(core::AsText(Bytes.subspan(JsonOffset, Header->JsonBytes)));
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
        std::string Hash;
        Item.ReadRequired("path", Out.Path);
        Item.ReadRequired("hash", Hash);
        if (!core::Uuid::TryParse(Hash, Out.ContentHash)) {
            Out.ContentHash = {};
        }
    });
    Reader.ReadRaw("reflection", ReflectionJson);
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

core::Uuid HashText(std::string_view Text) noexcept {
    return core::ComputeContentHash128(core::TextBytes(Text));
}

std::optional<core::Uuid> HashFile(const std::filesystem::path& Path) {
    const std::optional<std::vector<u8>> Bytes = ReadWholeFile(Path);
    if (!Bytes) {
        return std::nullopt;
    }
    return core::ComputeContentHash128(*Bytes);
}

std::filesystem::path EntryPath(
    const std::filesystem::path& Directory,
    const ShaderCompileRequest& Request,
    std::string_view SlangBuildTag
) {
    std::string Key = std::format(
        "{}\n{}\n{}\n{}\n{}\n{}\n",
        SlangBuildTag,
        Request.ModuleName,
        Request.SourcePath,
        Request.EntryPoint,
        core::EnumName(Request.Stage),
        Request.SourcePath.empty() ? HashText(Request.SourceCode).ToString() : std::string{}
    );
    for (const std::string& SearchPath : Request.SearchPaths) {
        Key += SearchPath;
        Key += '\n';
    }
    return Directory / (HashText(Key).ToString() + ".shader");
}

std::optional<Entry> Load(const std::filesystem::path& Path, const SourceFile& MainSource) {
    const std::optional<std::vector<u8>> Bytes = ReadWholeFile(Path);
    if (!Bytes) {
        return std::nullopt;
    }
    std::optional<Entry> Parsed = ParseEntry(*Bytes);
    if (!Parsed || Parsed->Sources.empty() || Parsed->Sources.front().Path != MainSource.Path ||
        Parsed->Sources.front().ContentHash != MainSource.ContentHash) {
        return std::nullopt;
    }
    for (usize Index = 1; Index < Parsed->Sources.size(); ++Index) {
        const SourceFile& Source = Parsed->Sources[Index];
        const std::optional<core::Uuid> Current = HashFile(platform::Utf8ToPath(Source.Path));
        if (!Current || *Current != Source.ContentHash) {
            return std::nullopt;
        }
    }
    return Parsed;
}

bool Store(const std::filesystem::path& Path, const Entry& Value) {
    core::Json Sources = core::Json::MakeArray();
    for (const SourceFile& Source : Value.Sources) {
        Sources.PushBack({{"path", Source.Path}, {"hash", Source.ContentHash.ToString()}});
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
