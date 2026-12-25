#include "ValidationLayerDirectory.h"

namespace plana::rhi {

const char* FindInstalledValidationLayerDirectory() {
#if defined(PLANA_VCPKG_VALIDATION_LAYER_DIR)
    return PLANA_VCPKG_VALIDATION_LAYER_DIR;
#else
    return nullptr;
#endif
}

}  // namespace plana::rhi
