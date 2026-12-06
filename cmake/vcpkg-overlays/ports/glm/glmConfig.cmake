# glm::glm for the header-only port: only the install include root, which reaches glm as <plana/core/detail/glm/...>.
if(NOT TARGET glm::glm)
    get_filename_component(_plana_glm_prefix "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    add_library(glm::glm INTERFACE IMPORTED)
    set_target_properties(glm::glm PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_plana_glm_prefix}/include")
    unset(_plana_glm_prefix)
endif()
set(glm_FOUND TRUE)
