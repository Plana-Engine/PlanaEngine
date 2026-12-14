#pragma once

#include <array>
#include <filesystem>
#include <memory>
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

// One field of a struct as the shader lays it out in memory (push constant block or buffer element).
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
    // `StructuredBuffer<T>` (or an array of them) with a struct `T`: the byte layout of one `T`, so tests can
    // compare it with the C++ mirror struct. Empty for every other binding.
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

    // Every field, so FromJson(ToJson()) equals the reflection (the shader cache stores it this way).
    [[nodiscard]] core::Json ToJson() const;
    [[nodiscard]] static core::Result<ShaderReflection> FromJson(const core::Json& Json);
};

struct ShaderCompileRequest {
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
    // Folder that keeps compiled shaders (SPIR-V and reflection) between runs, one file per module, entry point and
    // stage. A kept result is used only while every source file its compile read (the module and each file it
    // imports or includes) has the same contents and the Slang build is the same, so it never differs from a fresh
    // compile. Empty: every Compile runs Slang.
    std::filesystem::path CacheDirectory;
};

// Slang -> SPIR-V shader compiler & reflection extractor. Development builds only: PLANA_SHIPPING builds read the
// SPIR-V render::CookShaders wrote and do not build or link this compiler.
// Slang SDK headers are strictly isolated inside ShaderCompiler.cpp.
class ShaderCompiler {
public:
    ShaderCompiler();
    ~ShaderCompiler();

    ShaderCompiler(const ShaderCompiler&) = delete;
    ShaderCompiler& operator=(const ShaderCompiler&) = delete;

    [[nodiscard]] bool Initialize(const ShaderCompilerConfig& Config);
    void Shutdown();

    [[nodiscard]] bool IsInitialized() const noexcept;

    [[nodiscard]] CompiledShaderBlob Compile(const ShaderCompileRequest& Request);

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::rhi
