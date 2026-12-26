#pragma once

#include <array>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/rhi/RhiTypes.h"

namespace plana::rhi {

enum class ShaderDescriptorKind : u8 {
    Unknown = 0,
    UniformBuffer = 1,
    StorageBuffer = 2,
    SampledTexture = 3,
    StorageTexture = 4,
    CombinedTextureSampler = 5,
    Sampler = 6,
};

struct ReflectedStructField {
    std::string Name;
    u32 OffsetBytes = 0;
    u32 SizeBytes = 0;

    [[nodiscard]] bool operator==(const ReflectedStructField&) const = default;
};

struct ReflectedBinding {
    std::string Name;
    ShaderDescriptorKind Kind = ShaderDescriptorKind::Unknown;
    u32 Set = 0;
    u32 Binding = 0;
    u32 Count = 1;
    u32 ElementStrideBytes = 0;
    std::vector<ReflectedStructField> ElementFields;

    [[nodiscard]] bool operator==(const ReflectedBinding&) const = default;
};

struct ReflectedVertexInput {
    std::string Name;
    std::string SemanticName;
    u32 SemanticIndex = 0;
    u32 Location = 0;
    u32 ScalarCount = 0;

    [[nodiscard]] bool operator==(const ReflectedVertexInput&) const = default;
};

struct ShaderReflection {
    std::string EntryPoint;
    std::string SpirvEntryPoint;
    ShaderStage Stage = ShaderStage::Vertex;
    u32 PushConstantBytes = 0;
    std::vector<ReflectedStructField> PushConstantFields;
    std::vector<ReflectedBinding> Bindings;
    std::vector<ReflectedVertexInput> VertexInputs;
    std::array<u32, 3> ThreadGroupSize{1, 1, 1};

    [[nodiscard]] bool operator==(const ShaderReflection&) const = default;

    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<ShaderReflection> FromJson(const core::Json& Json);
};

struct ShaderCompileOptions {
    std::string ModuleName = "ShaderModule";
    std::string SourcePath;
    std::string SourceCode;
    std::string EntryPoint = "Main";
    ShaderStage Stage = ShaderStage::Vertex;
    std::vector<std::string> SearchPaths;
};

struct CompiledShaderBlob {
    bool Success = false;
    std::vector<u32> SpirvWords;
    ShaderReflection Reflection;
    std::string Diagnostics;
};

struct ShaderCompilerConfig {
    std::filesystem::path CacheDirectory;
};

class ShaderCompiler {
public:
    ShaderCompiler();
    ~ShaderCompiler();

    ShaderCompiler(const ShaderCompiler&) = delete;
    ShaderCompiler& operator=(const ShaderCompiler&) = delete;

    [[nodiscard]] core::Result<void> Initialize(const ShaderCompilerConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] CompiledShaderBlob Compile(const ShaderCompileOptions& Request);
    // On all processor cores, each file read once. The results are in the order of the requests.
    [[nodiscard]] std::vector<CompiledShaderBlob> Compile(std::span<const ShaderCompileOptions> Requests);

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::rhi
