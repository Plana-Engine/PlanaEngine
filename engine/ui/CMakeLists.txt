add_compile_definitions(PLANA_LOG_CATEGORY=Ui)
add_library(plana_ui STATIC
    src/GlyphDistanceField.cpp
    src/UiBind.cpp
    src/UiAnimation.cpp
    src/UiComponents.cpp
    src/UiFocus.cpp
    src/UiLayout.cpp
    src/UiList.cpp
    src/UiScreenFile.cpp
    src/UiStack.cpp
    src/UiStyle.cpp
    src/UiText.cpp
    src/UiTextInput.cpp
    src/UiTransition.cpp
    src/UiWorld.cpp
)
add_library(plana::ui ALIAS plana_ui)
plana_optimize_in_debug(plana_ui)

target_include_directories(plana_ui
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_ui
    PUBLIC
        plana::core
        plana::world
    PRIVATE
        plana::compiler_options
        yoga::yogacore
        Freetype::Freetype
        harfbuzz::harfbuzz
)
