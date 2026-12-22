#pragma once

#include <filesystem>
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
};

struct Entry {
    std::vector<SourceFile> Sources;
    std::vector<u32> SpirvWords;
    ShaderReflection Reflection;
};

[[nodiscard]] u64 HashText(std::string_view Text) noexcept;

[[nodiscard]] std::filesystem::path EntryPath(
    const std::filesystem::path& Directory,
    const ShaderCompileRequest& Request,
    std::string_view SlangBuildTag
);

[[nodiscard]] std::optional<Entry> Load(const std::filesystem::path& Path, const SourceFile& MainSource);

[[nodiscard]] core::Result<void> Store(const std::filesystem::path& Path, const Entry& Value);

[[nodiscard]] std::optional<u64> HashFile(const std::filesystem::path& Path);

}  // namespace plana::rhi::shader_cache
