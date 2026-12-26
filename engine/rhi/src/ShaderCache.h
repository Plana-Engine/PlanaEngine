#pragma once

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::rhi::shader_cache {

struct SourceFile {
    std::string Path;
    u64 ContentHash = 0;

    [[nodiscard]] bool operator==(const SourceFile&) const = default;
};

struct Entry {
    std::vector<SourceFile> Sources;
    std::vector<u32> SpirvWords;
    ShaderReflection Reflection;
};

struct SourceText {
    std::string Content;
    u64 Hash = 0;
};

// The files as they were when first asked for, so that shaders compiled together all see the same text.
class SourceTexts {
public:
    // Null when the file cannot be read.
    [[nodiscard]] const SourceText* Find(const std::string& Path);

private:
    std::mutex Mutex;
    std::map<std::string, std::optional<SourceText>> Texts;
};

[[nodiscard]] u64 HashText(std::string_view Text) noexcept;

[[nodiscard]] std::filesystem::path EntryPath(
    const std::filesystem::path& Directory,
    const ShaderCompileOptions& Options,
    std::string_view SlangBuildTag
);

[[nodiscard]] std::optional<Entry> Load(const std::filesystem::path& Path);
// Whether its sources still have the text it was compiled from.
[[nodiscard]] bool IsCurrent(const Entry& Value, const SourceFile& MainSource, SourceTexts& Files);

[[nodiscard]] core::Result<void> Store(const std::filesystem::path& Path, const Entry& Value);

}  // namespace plana::rhi::shader_cache
