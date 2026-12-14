add_library(plana_ui STATIC
    src/UiBind.cpp
    src/UiComponents.cpp
    src/UiFocus.cpp
    src/UiLayout.cpp
    src/UiStack.cpp
    src/UiStyle.cpp
    src/UiText.cpp
    src/UiTransition.cpp
    src/UiWorld.cpp
)
add_library(plana::ui ALIAS plana_ui)
# Layout and the draw list run every rendered frame over every UI node.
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
        # Hidden behind the layout system (src/UiLayout.cpp).
        yoga::yogacore
        # Hidden behind the text service (src/UiText.cpp).
        Freetype::Freetype
        harfbuzz::harfbuzz
)
