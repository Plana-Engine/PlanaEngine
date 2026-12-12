#pragma once

// The disk cache of ShaderCompiler (ShaderCompilerConfig::CacheDirectory): one file per module, entry point and
// stage holding the SPIR-V, the reflection and the content hash of every source file the compile read. A cache file
// is used only while each of those files still hashes the same, so a kept result never differs from a fresh compile;
// a changed source overwrites the file on the next compile.

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::rhi::shader_cache {

struct SourceFile {
    std::string Path;
    core::Uuid ContentHash;
};

struct Entry {
    // The compiled module's own text first (under its source path), then every file it imports or includes.
    std::vector<SourceFile> Sources;
    std::vector<u32> SpirvWords;
    ShaderReflection Reflection;
};

[[nodiscard]] core::Uuid HashText(std::string_view Text) noexcept;

// The cache file of Request in Directory; SlangBuildTag keeps results of another Slang build apart.
[[nodiscard]] std::filesystem::path EntryPath(
    const std::filesystem::path& Directory,
    const ShaderCompileRequest& Request,
    std::string_view SlangBuildTag
);

// The entry at Path when it reads whole, its first source is MainSource (the text about to be compiled) and every
// other source file still has the hash it was stored with; std::nullopt otherwise (missing, stale or damaged).
[[nodiscard]] std::optional<Entry> Load(const std::filesystem::path& Path, const SourceFile& MainSource);

// Writes Value to Path (atomically); false when the folder cannot be written.
[[nodiscard]] bool Store(const std::filesystem::path& Path, const Entry& Value);

// The hash of a source file's bytes; std::nullopt when it cannot be read.
[[nodiscard]] std::optional<core::Uuid> HashFile(const std::filesystem::path& Path);

}  // namespace plana::rhi::shader_cache
