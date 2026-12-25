# Each build writes down when it started, and an executable it finished or found current gets that time in
# <executable>.built (seconds since 1970). A source newer than that time is not in the executable. The time of the
# executable itself cannot tell: Ninja links only when an input changed, and a source saved during the build is older
# than the link. Read by scripts/dev/plana_mcp.py and scripts/dev/build_helpers.ps1.
if(CMAKE_SCRIPT_MODE_FILE)
    string(TIMESTAMP _now "%s.%f" UTC)
    file(WRITE "${PLANA_OUTPUT_FILE}" "${_now}\n")
    return()
endif()

set(PLANA_BUILD_START_FILE "${CMAKE_BINARY_DIR}/build_started.txt")

# Runs in every build; plana_core depends on it, so everything built on the engine compiles after it.
add_custom_target(plana_build_start
    COMMAND "${CMAKE_COMMAND}" "-DPLANA_OUTPUT_FILE=${PLANA_BUILD_START_FILE}" -P "${CMAKE_CURRENT_LIST_FILE}"
    BYPRODUCTS "${PLANA_BUILD_START_FILE}"
    COMMENT "Noting when this build starts"
    VERBATIM
)

# LAST_TARGET is what the build finishes last for EXECUTABLE: itself, or the library it loads at run time.
function(plana_record_build EXECUTABLE LAST_TARGET)
    set(_record COMMAND "${CMAKE_COMMAND}" -E copy "${PLANA_BUILD_START_FILE}" "$<TARGET_FILE:${EXECUTABLE}>.built")
    # For a build of one target, which reaches this only when it links; a whole build also records what was current.
    add_custom_command(TARGET ${LAST_TARGET} POST_BUILD ${_record} VERBATIM)
    add_custom_target(${EXECUTABLE}_build_record ALL ${_record} COMMENT "Recording the build of ${EXECUTABLE}" VERBATIM)
    add_dependencies(${EXECUTABLE}_build_record ${LAST_TARGET})
endfunction()
