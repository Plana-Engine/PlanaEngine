# Read when cargo builds SDL on Linux. SDL refuses to build when a part of the X11 headers is missing; here it then
# builds without windows, which tests, tools and servers do not need.
set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "")
set(SDL_WAYLAND OFF CACHE BOOL "")
foreach(_header Xlib.h Xcursor/Xcursor.h extensions/XInput2.h extensions/XTest.h extensions/Xdbe.h extensions/Xfixes.h
        extensions/Xrandr.h extensions/scrnsaver.h)
    if(NOT EXISTS "/usr/include/X11/${_header}")
        set(SDL_X11 OFF CACHE BOOL "")
    endif()
endforeach()
