# magic_enum::magic_enum for the header-only port: only the install include root, which reaches magic_enum as
# <plana/core/detail/magic_enum/...>.
if(NOT TARGET magic_enum::magic_enum)
    get_filename_component(_plana_magic_enum_prefix "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    add_library(magic_enum::magic_enum INTERFACE IMPORTED)
    set_target_properties(magic_enum::magic_enum PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${_plana_magic_enum_prefix}/include"
    )
    unset(_plana_magic_enum_prefix)
endif()
set(magic_enum_FOUND TRUE)
