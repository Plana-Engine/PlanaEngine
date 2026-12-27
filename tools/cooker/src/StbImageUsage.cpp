// Isolates the stb_image single-translation-unit implementation with third-party compiler warnings suppressed, so
// TextureCooker.cpp sees only its declarations and static analysis of the cooker never walks into stb's own code.

#include <cstdlib>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#pragma clang diagnostic ignored "-Wextra"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#define STB_IMAGE_IMPLEMENTATION
// Zeroed, because stb_image returns the part of a cut-off picture that it could not read as it was allocated.
#define STBI_MALLOC(Size) std::calloc(1, Size)
#define STBI_REALLOC(Memory, Size) std::realloc(Memory, Size)
#define STBI_FREE(Memory) std::free(Memory)
#include <stb_image.h>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
