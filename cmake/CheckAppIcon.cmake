# App icon check: cmake/windows/plana.ico holds a hand-drawn image for each size Windows shows without scaling
# (16 and 32 px in the taskbar and title bar, 48 px in Explorer, 256 px in large views). A missing size makes Windows
# shrink the 256 px image, which turns the small icon to mush.
# Usage: cmake -DSOURCE_ROOT=<repo> -P cmake/CheckAppIcon.cmake
cmake_minimum_required(VERSION 3.25)

if(NOT DEFINED SOURCE_ROOT)
    message(FATAL_ERROR "SOURCE_ROOT must be provided to CheckAppIcon.cmake")
endif()

set(ICON_PATH "${SOURCE_ROOT}/cmake/windows/plana.ico")
if(NOT EXISTS "${ICON_PATH}")
    message(FATAL_ERROR "App icon missing: ${ICON_PATH}")
endif()

# ICONDIR: reserved u16 = 0, type u16 = 1 (icon), count u16; then 16-byte entries whose first byte is the width
# (0 means 256).
file(READ "${ICON_PATH}" ICON_HEADER LIMIT 6 HEX)
if(NOT ICON_HEADER MATCHES "^00000100")
    message(FATAL_ERROR "${ICON_PATH} is not an .ico file (header ${ICON_HEADER})")
endif()
string(SUBSTRING "${ICON_HEADER}" 8 2 COUNT_LO)
string(SUBSTRING "${ICON_HEADER}" 10 2 COUNT_HI)
math(EXPR ICON_COUNT "0x${COUNT_HI}${COUNT_LO}")

set(ICON_SIZES "")
math(EXPR LAST_INDEX "${ICON_COUNT} - 1")
foreach(INDEX RANGE ${LAST_INDEX})
    math(EXPR ENTRY_OFFSET "6 + ${INDEX} * 16")
    file(READ "${ICON_PATH}" WIDTH_HEX OFFSET ${ENTRY_OFFSET} LIMIT 1 HEX)
    math(EXPR WIDTH "0x${WIDTH_HEX}")
    if(WIDTH EQUAL 0)
        set(WIDTH 256)
    endif()
    list(APPEND ICON_SIZES ${WIDTH})
endforeach()

foreach(REQUIRED_SIZE IN ITEMS 16 32 48 256)
    if(NOT REQUIRED_SIZE IN_LIST ICON_SIZES)
        message(FATAL_ERROR "${ICON_PATH} has no ${REQUIRED_SIZE}px image (has: ${ICON_SIZES}). "
            "Re-render every size from docs/branding/plana_icon.svg.")
    endif()
endforeach()
message(STATUS "App icon OK: ${ICON_SIZES}")
