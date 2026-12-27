# The one list of which engine modules each target may depend on. cmake/VerifyModuleDag.cmake compares it with the real
# links at configure, cmake/CheckArchitecture.cmake with the docs/ARCHITECTURE.md 2.1 table and section 2 diagram.
# Usage: include it, then plana_module_dependencies(<out> plana::render) gives "plana::core;plana::platform;...".

# "<target>|<dependency> <dependency> ..." in layer order: a target lists only entries above it (checked), so the
# graph has no cycles. The 2.1 table's dependency cells stay ASCII (CMake regex reads bytes).
set(PLANA_MODULE_DEPENDENCIES
    "plana::core|"
    "plana::platform|core"
    "plana::asset|core platform"
    "plana::rhi|core platform"
    "plana::render|core platform asset rhi"
    "plana::particles|core platform"
    "plana::world|core platform"
    "plana::physics|core platform asset world"
    "plana::weather|core world"
    "plana::anim|core platform asset world weather"
    "plana::cloth|core asset world physics anim"
    "plana::audio|core platform asset"
    "plana::video|core asset"
    "plana::ui|core platform world"
    "plana::navigation|core world physics"
    "plana::ai|core platform world physics navigation"
    "plana::water|core platform asset world physics"
    "plana::landscape|core world physics"
    "plana::net|core platform world"
    "plana::gameplay|core platform asset world physics anim navigation ai water weather"
    "plana::render_extract|core platform asset render particles world physics anim cloth water landscape weather"
    "plana::runtime|core platform asset rhi render particles world physics anim cloth audio video gameplay render_extract ui navigation ai water landscape weather net"
    "plana::launch|core platform gameplay runtime"
    "plana::agent|core platform asset particles render audio world gameplay render_extract runtime"
    "plana::cooker_lib|core platform asset"
    "plana::launcher_lib|rhi"
    "plana::editor|core platform asset render world particles physics anim ui gameplay render_extract runtime agent"
    "plana::cli_lib|core platform rhi render audio gameplay runtime launch agent editor"
)

set(PLANA_MODULE_TARGETS ${PLANA_MODULE_DEPENDENCIES})
list(TRANSFORM PLANA_MODULE_TARGETS REPLACE "\\|.*$" "")

function(plana_module_dependencies OUT_VAR TARGET_NAME)
    list(FIND PLANA_MODULE_TARGETS "${TARGET_NAME}" _index)
    if(_index EQUAL -1)
        message(FATAL_ERROR "cmake/ModuleDependencies.cmake does not list '${TARGET_NAME}'.")
    endif()
    list(GET PLANA_MODULE_DEPENDENCIES ${_index} _entry)
    string(REGEX REPLACE "^.*\\|" "" _names "${_entry}")
    separate_arguments(_names)
    list(TRANSFORM _names PREPEND "plana::")
    set(${OUT_VAR} "${_names}" PARENT_SCOPE)
endfunction()
