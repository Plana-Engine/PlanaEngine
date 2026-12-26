#include "plana/rhi/ShaderCompiler.h"

#include <slang-com-ptr.h>
#include <slang.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>

#include "ShaderCache.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Thread.h"
#include "plana/platform/FileUtility.h"

namespace plana::rhi {

namespace {

SlangStage ToSlangStage(ShaderStage Stage) noexcept {
    switch (Stage) {
        case ShaderStage::Vertex:
            return SLANG_STAGE_VERTEX;
        case ShaderStage::Fragment:
            return SLANG_STAGE_FRAGMENT;
        case ShaderStage::Compute:
            return SLANG_STAGE_COMPUTE;
    }
    return SLANG_STAGE_NONE;
}

ShaderDescriptorKind MapBindingType(slang::BindingType BindingKind) noexcept {
    switch (BindingKind) {
        case slang::BindingType::ConstantBuffer:
            return ShaderDescriptorKind::UniformBuffer;
        case slang::BindingType::RawBuffer:
        case slang::BindingType::TypedBuffer:
        case slang::BindingType::MutableRawBuffer:
        case slang::BindingType::MutableTypedBuffer:
            return ShaderDescriptorKind::StorageBuffer;
        case slang::BindingType::Texture:
            return ShaderDescriptorKind::SampledTexture;
        case slang::BindingType::MutableTexture:
            return ShaderDescriptorKind::StorageTexture;
        case slang::BindingType::CombinedTextureSampler:
            return ShaderDescriptorKind::CombinedTextureSampler;
        case slang::BindingType::Sampler:
            return ShaderDescriptorKind::Sampler;
        default:
            return ShaderDescriptorKind::Unknown;
    }
}

std::string ExtractSpirvOpEntryPointName(const std::vector<u32>& Words) {
    if (Words.size() < 6 || Words[0] != 0x07230203u) {
        return {};
    }
    usize Cursor = 5;
    while (Cursor < Words.size()) {
        const u32 InstructionWord = Words[Cursor];
        const u32 WordCount = InstructionWord >> 16u;
        const u32 OpCode = InstructionWord & 0xFFFFu;
        if (WordCount == 0 || Cursor + WordCount > Words.size()) {
            break;
        }
        if (OpCode == 15u && WordCount >= 4u) {
            const auto* RawChars = reinterpret_cast<const char*>(&Words[Cursor + 3]);
            const usize MaxBytes = (WordCount - 3u) * sizeof(u32);
            usize StringLength = 0;
            while (StringLength < MaxBytes && RawChars[StringLength] != '\0') {
                ++StringLength;
            }
            return {RawChars, StringLength};
        }
        Cursor += WordCount;
    }
    return {};
}

[[nodiscard]] core::Unexpected FailWith(std::string_view Step, slang::IBlob* Diagnostics) {
    const std::string_view Reason = Diagnostics == nullptr
        ? std::string_view()
        : std::string_view(static_cast<const char*>(Diagnostics->getBufferPointer()), Diagnostics->getBufferSize());
    return core::Fail(core::ErrorCode::InvalidData, std::format("{}: {}", Step, Reason));
}

void ExtractStructFields(slang::TypeLayoutReflection* StructLayout, std::vector<ReflectedStructField>& OutFields) {
    const u32 FieldCount = StructLayout->getFieldCount();
    for (u32 FieldIndex = 0; FieldIndex < FieldCount; ++FieldIndex) {
        slang::VariableLayoutReflection* Field = StructLayout->getFieldByIndex(FieldIndex);
        if (Field == nullptr) {
            continue;
        }
        const char* FieldName = Field->getName() != nullptr ? Field->getName() : "";
        const usize Offset = Field->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM);
        const usize Size =
            Field->getTypeLayout() != nullptr ? Field->getTypeLayout()->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM) : 0u;
        OutFields.push_back(
            ReflectedStructField{
                .Name = FieldName,
                .OffsetBytes = static_cast<u32>(Offset),
                .SizeBytes = static_cast<u32>(Size),
            }
        );
    }
}

slang::TypeLayoutReflection* FindStructuredBufferElement(slang::TypeLayoutReflection* TypeLayout) {
    if (TypeLayout != nullptr && TypeLayout->getKind() == slang::TypeReflection::Kind::Array) {
        TypeLayout = TypeLayout->getElementTypeLayout();
    }
    if (TypeLayout == nullptr || TypeLayout->getKind() != slang::TypeReflection::Kind::Resource ||
        (TypeLayout->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) != SLANG_STRUCTURED_BUFFER) {
        return nullptr;
    }
    slang::TypeLayoutReflection* Element = TypeLayout->getElementTypeLayout();
    if (Element == nullptr || Element->getKind() != slang::TypeReflection::Kind::Struct) {
        return nullptr;
    }
    return Element;
}

void ExtractParameterReflection(slang::VariableLayoutReflection* Param, ShaderReflection& OutReflection) {
    if (Param == nullptr) {
        return;
    }
    slang::TypeLayoutReflection* TypeLayout = Param->getTypeLayout();
    if (TypeLayout == nullptr) {
        return;
    }

    const char* ParamName = Param->getName() != nullptr ? Param->getName() : "";
    const slang::ParameterCategory Category = Param->getCategory();

    if (Category == slang::ParameterCategory::PushConstantBuffer) {
        slang::TypeLayoutReflection* ElementLayout = TypeLayout->getElementTypeLayout();
        if (ElementLayout == nullptr) {
            ElementLayout = TypeLayout;
        }
        const usize TotalSize = ElementLayout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
        OutReflection.PushConstantBytes = std::max(OutReflection.PushConstantBytes, static_cast<u32>(TotalSize));

        ExtractStructFields(ElementLayout, OutReflection.PushConstantFields);
        return;
    }

    const SlangInt RangeCount = TypeLayout->getBindingRangeCount();
    for (SlangInt RangeIndex = 0; RangeIndex < RangeCount; ++RangeIndex) {
        const slang::BindingType RangeType = TypeLayout->getBindingRangeType(RangeIndex);
        const ShaderDescriptorKind Kind = MapBindingType(RangeType);
        if (Kind == ShaderDescriptorKind::Unknown) {
            continue;
        }
        const SlangInt RawCount = TypeLayout->getBindingRangeBindingCount(RangeIndex);
        const u32 BindingCount = (RawCount < 0) ? 0u : static_cast<u32>(RawCount);
        const u32 SetIndex = static_cast<u32>(Param->getBindingSpace());
        const u32 BindingIndex = static_cast<u32>(Param->getBindingIndex());

        ReflectedBinding Binding{
            .Name = ParamName,
            .Kind = Kind,
            .Set = SetIndex,
            .Binding = BindingIndex,
            .Count = BindingCount,
        };
        if (slang::TypeLayoutReflection* Element = FindStructuredBufferElement(TypeLayout)) {
            Binding.ElementStrideBytes = static_cast<u32>(Element->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM));
            ExtractStructFields(Element, Binding.ElementFields);
        }
        OutReflection.Bindings.push_back(std::move(Binding));
    }
}

// Reads the files a compile imports and includes, and notes the text each one had. Asking the disk again after the
// compile would note a newer text when the file was saved meanwhile.
class SourceReader final : public ISlangFileSystem {
public:
    explicit SourceReader(shader_cache::SourceTexts& InFiles)
        : Files(InFiles) {}

    // The compile owns it: Slang's reference counts change nothing.
    SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override {
        return 1;
    }
    SLANG_NO_THROW uint32_t SLANG_MCALL release() override {
        return 1;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(const SlangUUID& Id, void** OutObject) override {
        *OutObject = castAs(Id);
        return *OutObject != nullptr ? SLANG_OK : SLANG_E_NO_INTERFACE;
    }
    SLANG_NO_THROW void* SLANG_MCALL castAs(const SlangUUID& Id) override {
        const bool Known = Id == ISlangUnknown::getTypeGuid() || Id == ISlangCastable::getTypeGuid() ||
            Id == ISlangFileSystem::getTypeGuid();
        return Known ? static_cast<ISlangFileSystem*>(this) : nullptr;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(const char* Path, ISlangBlob** OutBlob) override {
        const core::Result<shader_cache::SourceText>& Text = Files.Read(Path);
        if (!Text) {
            return SLANG_E_NOT_FOUND;
        }
        Sources.push_back({.Path = Path, .ContentHash = Text->Hash});
        // Slang makes no blob without bytes, and an empty shader file means the same as an empty line.
        const std::string_view Content = Text->Content.empty() ? std::string_view{"\n"} : Text->Content;
        *OutBlob = slang_createBlob(Content.data(), Content.size());
        return SLANG_OK;
    }

    [[nodiscard]] const std::vector<shader_cache::SourceFile>& GetSources() const noexcept {
        return Sources;
    }

private:
    shader_cache::SourceTexts& Files;
    std::vector<shader_cache::SourceFile> Sources;
};

core::Json StructFieldsToJson(const std::vector<ReflectedStructField>& Fields) {
    core::Json FieldsJson = core::Json::MakeArray();
    for (const auto& Field : Fields) {
        FieldsJson.PushBack({
            {"name", Field.Name},
            {"offset_bytes", Field.OffsetBytes},
            {"size_bytes", Field.SizeBytes},
        });
    }
    return FieldsJson;
}

void ReadStructField(core::JsonObjectReader& Item, ReflectedStructField& Out) {
    Item.ReadRequired("name", Out.Name);
    Item.ReadRequired("offset_bytes", Out.OffsetBytes);
    Item.ReadRequired("size_bytes", Out.SizeBytes);
}

}  // namespace

core::Json ShaderReflection::ToJson() const {
    core::Json BindingsJson = core::Json::MakeArray();
    for (const auto& Binding : Bindings) {
        BindingsJson.PushBack({
            {"name", Binding.Name},
            {"kind", core::EnumName(Binding.Kind)},
            {"set", Binding.Set},
            {"binding", Binding.Binding},
            {"count", Binding.Count},
            {"element_stride_bytes", Binding.ElementStrideBytes},
            {"element_fields", StructFieldsToJson(Binding.ElementFields)},
        });
    }

    core::Json InputsJson = core::Json::MakeArray();
    for (const auto& Input : VertexInputs) {
        InputsJson.PushBack({
            {"name", Input.Name},
            {"semantic", Input.SemanticName},
            {"semantic_index", Input.SemanticIndex},
            {"location", Input.Location},
            {"scalar_count", Input.ScalarCount},
        });
    }

    return core::Json{
        {"entry_point", EntryPoint},
        {"spirv_entry_point", SpirvEntryPoint},
        {"stage", core::EnumName(Stage)},
        {"push_constant_bytes", PushConstantBytes},
        {"push_constant_fields", StructFieldsToJson(PushConstantFields)},
        {"bindings", BindingsJson},
        {"vertex_inputs", InputsJson},
        {"thread_group_size", {ThreadGroupSize[0], ThreadGroupSize[1], ThreadGroupSize[2]}},
    };
}

core::Result<ShaderReflection> ShaderReflection::FromJson(const core::Json& Json) {
    ShaderReflection Parsed;
    std::vector<u32> GroupSize;
    core::JsonObjectReader Reader(Json, "shader_reflection");
    Reader.ReadRequired("entry_point", Parsed.EntryPoint);
    Reader.ReadRequired("spirv_entry_point", Parsed.SpirvEntryPoint);
    Reader.ReadRequired("stage", Parsed.Stage);
    Reader.ReadRequired("push_constant_bytes", Parsed.PushConstantBytes);
    Reader.ReadArray("push_constant_fields", Parsed.PushConstantFields, ReadStructField);
    Reader.ReadArray("bindings", Parsed.Bindings, [](core::JsonObjectReader& Item, ReflectedBinding& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("kind", Out.Kind);
        Item.ReadRequired("set", Out.Set);
        Item.ReadRequired("binding", Out.Binding);
        Item.ReadRequired("count", Out.Count);
        Item.ReadRequired("element_stride_bytes", Out.ElementStrideBytes);
        Item.ReadArray("element_fields", Out.ElementFields, ReadStructField);
    });
    Reader.ReadArray("vertex_inputs", Parsed.VertexInputs, [](core::JsonObjectReader& Item, ReflectedVertexInput& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("semantic", Out.SemanticName);
        Item.ReadRequired("semantic_index", Out.SemanticIndex);
        Item.ReadRequired("location", Out.Location);
        Item.ReadRequired("scalar_count", Out.ScalarCount);
    });
    Reader.ReadRequired("thread_group_size", GroupSize);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (GroupSize.size() != Parsed.ThreadGroupSize.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "shader_reflection.thread_group_size: needs 3 numbers");
    }
    std::ranges::copy(GroupSize, Parsed.ThreadGroupSize.begin());
    return Parsed;
}

struct ShaderCompiler::ImplState {
    // Made by the first compile, because a start that finds every shader in the cache needs none.
    Slang::ComPtr<slang::IGlobalSession> GlobalSession;
    std::string BuildTag;
    std::filesystem::path CacheDirectory;
    // What this run read from the cache or put there, by its path: a reload reads none of it again.
    std::map<std::filesystem::path, std::shared_ptr<const shader_cache::Entry>> Entries;
    bool Initialized = false;
    bool CacheWriteFailed = false;
    // Inspect() reads them while another thread compiles.
    std::atomic<u64> CompiledCount = 0;
    std::atomic<u64> CacheHitCount = 0;
    std::atomic<u64> FailedCount = 0;
};

ShaderCompiler::ShaderCompiler()
    : Impl(std::make_unique<ImplState>()) {}

ShaderCompiler::~ShaderCompiler() {
    Shutdown();
}

core::Result<void> ShaderCompiler::Initialize(const ShaderCompilerConfig& Config) {
    if (Impl->Initialized) {
        return {};
    }
    Impl->CacheDirectory = Config.CacheDirectory;

    const char* Tag = spGetBuildTagString();
    Impl->BuildTag = (Tag != nullptr) ? Tag : "unknown";
    Impl->Initialized = true;
    PLANA_LOG_INFO("Initialized Slang compiler (version={})", Impl->BuildTag);
    return {};
}

void ShaderCompiler::Shutdown() {
    if (!Impl || !Impl->Initialized) {
        return;
    }
    Impl->GlobalSession = nullptr;
    Impl->Entries.clear();
    Impl->Initialized = false;
}

bool ShaderCompiler::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

namespace {

[[nodiscard]] usize HardwareThreads() {
    return std::max(1u, std::thread::hardware_concurrency());
}

// Slang threads cannot share a global session. Each takes 170 MB and as long to make as two small shaders to compile.
[[nodiscard]] usize ChooseCompileWorkers(usize CompileCount) {
    constexpr usize MostWorkers = 8;
    return CompileCount <= 2 ? std::min<usize>(CompileCount, 1)
                             : std::min({CompileCount, MostWorkers, HardwareThreads()});
}

[[nodiscard]] Slang::ComPtr<slang::IGlobalSession> CreateGlobalSession() {
    SlangGlobalSessionDesc Description{};
    Description.structureSize = sizeof(SlangGlobalSessionDesc);
    Description.apiVersion = SLANG_API_VERSION;
    Slang::ComPtr<slang::IGlobalSession> Session;
    if (SLANG_FAILED(slang::createGlobalSession(&Description, Session.writeRef()))) {
        return nullptr;
    }
    return Session;
}

[[nodiscard]] Slang::ComPtr<slang::ISession> CreateSpirvSession(
    slang::IGlobalSession& GlobalSession,
    const std::vector<std::string>& SearchPaths,
    ISlangFileSystem& Files
) {
    std::vector<const char*> RawSearchPaths;
    RawSearchPaths.reserve(SearchPaths.size());
    for (const std::string& PathString : SearchPaths) {
        RawSearchPaths.push_back(PathString.c_str());
    }

    std::array<slang::CompilerOptionEntry, 2> TargetOptions{};
    TargetOptions[0].name = slang::CompilerOptionName::VulkanUseEntryPointName;
    TargetOptions[0].value.kind = slang::CompilerOptionValueKind::Int;
    TargetOptions[0].value.intValue0 = 1;

    TargetOptions[1].name = slang::CompilerOptionName::EmitSpirvDirectly;
    TargetOptions[1].value.kind = slang::CompilerOptionValueKind::Int;
    TargetOptions[1].value.intValue0 = 1;

    slang::TargetDesc Target{};
    Target.structureSize = sizeof(slang::TargetDesc);
    Target.format = SLANG_SPIRV;
    Target.profile = GlobalSession.findProfile("spirv_1_5");
    Target.forceGLSLScalarBufferLayout = true;
    Target.compilerOptionEntries = TargetOptions.data();
    Target.compilerOptionEntryCount = static_cast<u32>(TargetOptions.size());

    slang::SessionDesc SessionDesc{};
    SessionDesc.structureSize = sizeof(slang::SessionDesc);
    SessionDesc.targets = &Target;
    SessionDesc.targetCount = 1;
    SessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
    SessionDesc.searchPaths = RawSearchPaths.empty() ? nullptr : RawSearchPaths.data();
    SessionDesc.searchPathCount = static_cast<SlangInt>(RawSearchPaths.size());
    SessionDesc.fileSystem = &Files;

    Slang::ComPtr<slang::ISession> Session;
    if (SLANG_FAILED(GlobalSession.createSession(SessionDesc, Session.writeRef()))) {
        return nullptr;
    }
    return Session;
}

// A shader that is not in the cache.
struct PendingCompile {
    const ShaderCompileOptions* Options = nullptr;
    core::Result<CompiledShaderBlob>* Result = nullptr;
    std::string VirtualPath;
    std::string_view SourceText;
    u64 SourceHash = 0;
    std::vector<std::string> SearchPaths;
    std::filesystem::path CachePath;
    std::shared_ptr<const shader_cache::Entry> Entry;

    [[nodiscard]] auto ModuleKey() const {
        return std::tie(Options->ModuleName, VirtualPath, SourceText, SearchPaths);
    }
};

// A module with what it imports. Reading it takes longer than most of its entry points, so they share it.
struct LoadedModule {
    explicit LoadedModule(shader_cache::SourceTexts& Files)
        : Imported(Files) {}

    SourceReader Imported;
    Slang::ComPtr<slang::ISession> Session;
    slang::IModule* Module = nullptr;
};

[[nodiscard]] core::Result<std::unique_ptr<LoadedModule>> LoadModule(
    slang::IGlobalSession& GlobalSession,
    const PendingCompile& Compile,
    shader_cache::SourceTexts& Files
) {
    auto Loaded = std::make_unique<LoadedModule>(Files);
    Loaded->Session = CreateSpirvSession(GlobalSession, Compile.SearchPaths, Loaded->Imported);
    if (Loaded->Session == nullptr) {
        return core::Fail(core::ErrorCode::Internal, "Failed to create Slang compilation session");
    }
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    Loaded->Module = Loaded->Session->loadModuleFromSourceString(
        Compile.Options->ModuleName.c_str(),
        Compile.VirtualPath.c_str(),
        std::string(Compile.SourceText).c_str(),
        DiagnosticsBlob.writeRef()
    );
    if (Loaded->Module == nullptr) {
        return FailWith("Slang module load failed", DiagnosticsBlob.get());
    }
    return Loaded;
}

[[nodiscard]] core::Result<Slang::ComPtr<slang::IComponentType>> LinkProgram(
    slang::ISession& Session,
    slang::IModule& Module,
    const ShaderCompileOptions& Options
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    Slang::ComPtr<slang::IEntryPoint> EntryPoint;
    const SlangResult EntryPointResult = Module.findAndCheckEntryPoint(
        Options.EntryPoint.c_str(),
        ToSlangStage(Options.Stage),
        EntryPoint.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    if (SLANG_FAILED(EntryPointResult) || EntryPoint == nullptr) {
        return FailWith(std::format("Slang entry point '{}' not found", Options.EntryPoint), DiagnosticsBlob.get());
    }

    const std::array<slang::IComponentType*, 2> Components = {&Module, EntryPoint.get()};
    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> Composite;
    const SlangResult ComponentResult = Session.createCompositeComponentType(
        Components.data(),
        static_cast<SlangInt>(Components.size()),
        Composite.writeRef(),
        DiagnosticsBlob.writeRef()
    );
    if (SLANG_FAILED(ComponentResult) || Composite == nullptr) {
        return FailWith("Slang program was not put together", DiagnosticsBlob.get());
    }

    DiagnosticsBlob = nullptr;
    Slang::ComPtr<slang::IComponentType> LinkedProgram;
    const SlangResult LinkResult = Composite->link(LinkedProgram.writeRef(), DiagnosticsBlob.writeRef());
    if (SLANG_FAILED(LinkResult) || LinkedProgram == nullptr) {
        return FailWith("Slang link failed", DiagnosticsBlob.get());
    }
    return LinkedProgram;
}

[[nodiscard]] core::Result<CompiledShaderBlob> ExtractSpirv(
    slang::IComponentType& LinkedProgram,
    const ShaderCompileOptions& Options
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    Slang::ComPtr<slang::IBlob> SpirvBlob;
    const SlangResult CodeResult =
        LinkedProgram.getEntryPointCode(0, 0, SpirvBlob.writeRef(), DiagnosticsBlob.writeRef());
    if (SLANG_FAILED(CodeResult) || SpirvBlob == nullptr || SpirvBlob->getBufferSize() == 0 ||
        (SpirvBlob->getBufferSize() % sizeof(u32)) != 0) {
        return FailWith("Slang SPIR-V codegen failed", DiagnosticsBlob.get());
    }

    CompiledShaderBlob Result{.Reflection = {.EntryPoint = Options.EntryPoint, .Stage = Options.Stage}};
    const usize WordCount = SpirvBlob->getBufferSize() / sizeof(u32);
    Result.SpirvWords.resize(WordCount);
    std::memcpy(Result.SpirvWords.data(), SpirvBlob->getBufferPointer(), SpirvBlob->getBufferSize());

    const std::string ParsedEntryName = ExtractSpirvOpEntryPointName(Result.SpirvWords);
    Result.Reflection.SpirvEntryPoint = ParsedEntryName.empty() ? Options.EntryPoint : ParsedEntryName;
    return Result;
}

void CollectVertexInput(slang::VariableLayoutReflection* Var, usize BaseLocation, ShaderReflection& Reflection) {
    const slang::ParameterCategory Cat = Var->getCategory();
    if (Cat != slang::ParameterCategory::VaryingInput) {
        return;
    }
    slang::TypeReflection* TypeRef = Var->getType();
    u32 Scalars = 1;
    if (TypeRef != nullptr && TypeRef->getKind() == slang::TypeReflection::Kind::Vector) {
        Scalars = static_cast<u32>(TypeRef->getElementCount());
    }
    Reflection.VertexInputs.push_back(
        ReflectedVertexInput{
            .Name = Var->getName() != nullptr ? Var->getName() : "",
            .SemanticName = Var->getSemanticName() != nullptr ? Var->getSemanticName() : "",
            .SemanticIndex = static_cast<u32>(Var->getSemanticIndex()),
            .Location = static_cast<u32>(BaseLocation + Var->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT)),
            .ScalarCount = Scalars,
        }
    );
}

void CollectVertexInputs(slang::VariableLayoutReflection* EntryPointParam, ShaderReflection& Reflection) {
    slang::TypeLayoutReflection* EntryPointType = EntryPointParam->getTypeLayout();
    if (EntryPointType == nullptr || EntryPointType->getKind() != slang::TypeReflection::Kind::Struct) {
        CollectVertexInput(EntryPointParam, 0, Reflection);
        return;
    }
    const usize BaseLocation = EntryPointParam->getOffset(SLANG_PARAMETER_CATEGORY_VARYING_INPUT);
    const u32 StructFields = EntryPointType->getFieldCount();
    for (u32 FIndex = 0; FIndex < StructFields; ++FIndex) {
        slang::VariableLayoutReflection* Field = EntryPointType->getFieldByIndex(FIndex);
        if (Field != nullptr) {
            CollectVertexInput(Field, BaseLocation, Reflection);
        }
    }
}

[[nodiscard]] core::Result<void> ReflectProgramLayout(
    slang::IComponentType& LinkedProgram,
    const ShaderCompileOptions& Options,
    CompiledShaderBlob& Result
) {
    Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
    slang::ProgramLayout* Layout = LinkedProgram.getLayout(0, DiagnosticsBlob.writeRef());
    if (Layout == nullptr) {
        return FailWith("Slang gave no layout", DiagnosticsBlob.get());
    }
    const u32 GlobalParamCount = Layout->getParameterCount();
    for (u32 Index = 0; Index < GlobalParamCount; ++Index) {
        ExtractParameterReflection(Layout->getParameterByIndex(Index), Result.Reflection);
    }

    slang::EntryPointReflection* EntryPointLayout =
        Layout->getEntryPointCount() > 0 ? Layout->getEntryPointByIndex(0) : nullptr;
    if (EntryPointLayout == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, "Slang gave no layout for the entry point");
    }
    if (Options.Stage == ShaderStage::Compute) {
        std::array<SlangUInt, 3> GroupDimensions{1, 1, 1};
        EntryPointLayout->getComputeThreadGroupSize(3, GroupDimensions.data());
        Result.Reflection.ThreadGroupSize = {
            static_cast<u32>(GroupDimensions[0]),
            static_cast<u32>(GroupDimensions[1]),
            static_cast<u32>(GroupDimensions[2]),
        };
    }
    const u32 EntryPointParamCount = EntryPointLayout->getParameterCount();
    for (u32 Index = 0; Index < EntryPointParamCount; ++Index) {
        slang::VariableLayoutReflection* EntryPointParam = EntryPointLayout->getParameterByIndex(Index);
        if (EntryPointParam == nullptr) {
            continue;
        }
        ExtractParameterReflection(EntryPointParam, Result.Reflection);
        if (Options.Stage == ShaderStage::Vertex) {
            CollectVertexInputs(EntryPointParam, Result.Reflection);
        }
    }
    return {};
}

struct CompileWorker {
    Slang::ComPtr<slang::IGlobalSession> GlobalSession;
    core::Result<std::unique_ptr<LoadedModule>> Module = nullptr;
    const PendingCompile* ModuleOf = nullptr;
    core::Result<void> Stored;
};

[[nodiscard]] core::Result<CompiledShaderBlob> CompileIn(LoadedModule& Loaded, const ShaderCompileOptions& Options) {
    const core::Result<Slang::ComPtr<slang::IComponentType>> LinkedProgram =
        LinkProgram(*Loaded.Session, *Loaded.Module, Options);
    if (!LinkedProgram) {
        return core::Fail(LinkedProgram.error());
    }
    core::Result<CompiledShaderBlob> Compiled = ExtractSpirv(**LinkedProgram, Options);
    if (!Compiled) {
        return Compiled;
    }
    if (core::Result<void> Reflected = ReflectProgramLayout(**LinkedProgram, Options, *Compiled); !Reflected) {
        return core::Fail(std::move(Reflected).error());
    }
    return Compiled;
}

[[nodiscard]] core::Result<void> KeepInCache(
    const LoadedModule& Loaded,
    const CompiledShaderBlob& Compiled,
    PendingCompile& Compile
) {
    if (Compile.CachePath.empty()) {
        return {};
    }
    auto Entry = std::make_shared<shader_cache::Entry>(shader_cache::Entry{
        .Sources = {{.Path = Compile.VirtualPath, .ContentHash = Compile.SourceHash}},
        .SpirvWords = Compiled.SpirvWords,
        .Reflection = Compiled.Reflection,
    });
    std::ranges::copy(Loaded.Imported.GetSources(), std::back_inserter(Entry->Sources));
    Compile.Entry = Entry;
    return shader_cache::Store(Compile.CachePath, *Entry);
}

// Calls Body(Worker, Index) for every index below Count, each worker on its own thread.
template <typename Function>
void ForEachOnWorkers(usize WorkerCount, usize Count, const Function& Body) {
    std::atomic<usize> Next = 0;
    const auto Work = [&](usize Worker) {
        for (usize Index = Next++; Index < Count; Index = Next++) {
            Body(Worker, Index);
        }
    };
    std::vector<std::jthread> Threads;
    for (usize Worker = 1; Worker < std::min(WorkerCount, Count); ++Worker) {
        Threads.push_back(core::StartThread([&Work, Worker] {
            Work(Worker);
        }));
    }
    Work(0);
}

}  // namespace

core::Result<CompiledShaderBlob> ShaderCompiler::Compile(const ShaderCompileOptions& Options) {
    return std::move(Compile(std::span(&Options, 1)).front());
}

std::vector<core::Result<CompiledShaderBlob>> ShaderCompiler::Compile(std::span<const ShaderCompileOptions> Shaders) {
    std::vector<core::Result<CompiledShaderBlob>> Results(
        Shaders.size(),
        core::Fail(core::ErrorCode::Internal, "ShaderCompiler is not initialized")
    );
    if (!IsInitialized()) {
        return Results;
    }
    shader_cache::SourceTexts Files;
    std::vector<PendingCompile> Asked(Shaders.size());

    // More threads wait for each other in the allocator: 28 were 2.5 times slower than one in a Windows Debug build.
    constexpr usize CacheReaders = 4;
    ForEachOnWorkers(CacheReaders, Shaders.size(), [&](usize, usize Index) {
        const ShaderCompileOptions& Options = Shaders[Index];
        PendingCompile Compile{
            .Options = &Options,
            .Result = &Results[Index],
            .VirtualPath = Options.SourcePath.empty() ? (Options.ModuleName + ".slang") : Options.SourcePath,
            .SourceText = Options.SourceCode,
            .SearchPaths = Options.SearchPaths,
        };
        if (!Options.SourceCode.empty() || Options.SourcePath.empty()) {
            Compile.SourceHash = shader_cache::HashText(Options.SourceCode);
        } else {
            const core::Result<shader_cache::SourceText>& Source = Files.Read(Options.SourcePath);
            if (!Source) {
                Results[Index] = core::Fail(Source.error());
                return;
            }
            Compile.SourceText = Source->Content;
            Compile.SourceHash = Source->Hash;
            if (const std::filesystem::path Folder = std::filesystem::path(Options.SourcePath).parent_path();
                !Folder.empty()) {
                Compile.SearchPaths.push_back(Folder.string());
            }
        }
        if (!Impl->CacheDirectory.empty()) {
            Compile.CachePath = shader_cache::EntryPath(Impl->CacheDirectory, Options, Impl->BuildTag);
            if (const auto Known = Impl->Entries.find(Compile.CachePath); Known != Impl->Entries.end()) {
                Compile.Entry = Known->second;
            } else if (std::optional<shader_cache::Entry> Cached = shader_cache::Load(Compile.CachePath)) {
                Compile.Entry = std::make_shared<shader_cache::Entry>(std::move(*Cached));
            }
        }
        if (Compile.Entry != nullptr) {
            const shader_cache::SourceFile MainSource{.Path = Compile.VirtualPath, .ContentHash = Compile.SourceHash};
            if (shader_cache::IsCurrent(*Compile.Entry, MainSource, Files)) {
                Results[Index] = CompiledShaderBlob{
                    .SpirvWords = Compile.Entry->SpirvWords,
                    .Reflection = Compile.Entry->Reflection,
                };
            }
        }
        Asked[Index] = std::move(Compile);
    });

    std::vector<PendingCompile*> Compiles;
    for (PendingCompile& Compile : Asked) {
        if (Compile.Result != nullptr && !*Compile.Result) {
            Compiles.push_back(&Compile);
        }
    }
    std::ranges::stable_sort(Compiles, {}, &PendingCompile::ModuleKey);

    std::vector<CompileWorker> Workers(ChooseCompileWorkers(Compiles.size()));
    if (!Workers.empty()) {
        Workers.front().GlobalSession = Impl->GlobalSession;
    }
    ForEachOnWorkers(Workers.size(), Compiles.size(), [&](usize Worker, usize Index) {
        PendingCompile& Compile = *Compiles[Index];
        CompileWorker& State = Workers[Worker];
        if (State.GlobalSession == nullptr) {
            State.GlobalSession = CreateGlobalSession();
        }
        if (State.GlobalSession == nullptr) {
            *Compile.Result = core::Fail(core::ErrorCode::Internal, "slang::createGlobalSession failed");
            return;
        }
        if (State.ModuleOf == nullptr || State.ModuleOf->ModuleKey() != Compile.ModuleKey()) {
            State.Module = LoadModule(*State.GlobalSession, Compile, Files);
            State.ModuleOf = &Compile;
        }
        if (!State.Module) {
            *Compile.Result = core::Fail(State.Module.error());
            return;
        }
        *Compile.Result = CompileIn(**State.Module, *Compile.Options);
        if (!*Compile.Result) {
            return;
        }
        if (core::Result<void> Stored = KeepInCache(**State.Module, **Compile.Result, Compile); !Stored) {
            State.Stored = std::move(Stored);
        }
    });

    if (!Workers.empty()) {
        Impl->GlobalSession = Workers.front().GlobalSession;
    }
    for (const CompileWorker& State : Workers) {
        if (!State.Stored && !Impl->CacheWriteFailed) {
            Impl->CacheWriteFailed = true;
            PLANA_LOG_WARN("Could not keep a compiled shader: {}", State.Stored.error().Message);
        }
    }
    for (PendingCompile& Compile : Asked) {
        if (Compile.Entry != nullptr) {
            Impl->Entries.insert_or_assign(std::move(Compile.CachePath), std::move(Compile.Entry));
        }
    }
    const u64 Failed =
        static_cast<u64>(std::ranges::count(Results, false, &core::Result<CompiledShaderBlob>::has_value));
    const u64 Compiled = static_cast<u64>(std::ranges::count_if(Compiles, [](const PendingCompile* Compile) {
        return Compile->Result->has_value();
    }));
    Impl->FailedCount += Failed;
    Impl->CompiledCount += Compiled;
    Impl->CacheHitCount += Results.size() - Failed - Compiled;
    return Results;
}

core::Json ShaderCompiler::Inspect() const {
    return core::Json{
        {"subsystem", "plana::rhi::ShaderCompiler"},
        {"initialized", Impl->Initialized},
        {"slang_build_tag", Impl->BuildTag},
        {"compiled_count", Impl->CompiledCount.load()},
        {"cache_directory", platform::PathToUtf8(Impl->CacheDirectory)},
        {"cache_hit_count", Impl->CacheHitCount.load()},
        {"failed_count", Impl->FailedCount.load()},
    };
}

}  // namespace plana::rhi
