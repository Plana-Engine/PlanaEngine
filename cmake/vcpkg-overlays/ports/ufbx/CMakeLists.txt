cmake_minimum_required(VERSION 3.25)
project(ufbx LANGUAGES C)

add_library(ufbx STATIC ufbx.c)
target_include_directories(ufbx PUBLIC "$<INSTALL_INTERFACE:include>")
target_include_directories(ufbx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
if(UNIX)
    target_link_libraries(ufbx PUBLIC m)
endif()

install(TARGETS ufbx EXPORT ufbxConfig ARCHIVE DESTINATION lib)
install(FILES ufbx.h DESTINATION include)
install(EXPORT ufbxConfig NAMESPACE ufbx:: DESTINATION share/ufbx)
