#pragma once

#include <filesystem>

#include "plana/core/Result.h"

namespace plana::platform {

class SharedLibrary final {
public:
    [[nodiscard]] static core::Result<SharedLibrary> Load(const std::filesystem::path& Path);

    SharedLibrary(SharedLibrary&& Other) noexcept;
    SharedLibrary& operator=(SharedLibrary&&) = delete;
    SharedLibrary(const SharedLibrary&) = delete;
    SharedLibrary& operator=(const SharedLibrary&) = delete;
    ~SharedLibrary();

    [[nodiscard]] void* FindFunction(const char* Name) const noexcept;

private:
    explicit SharedLibrary(void* InHandle) noexcept
        : Handle(InHandle) {}

    void* Handle = nullptr;
};

}  // namespace plana::platform
