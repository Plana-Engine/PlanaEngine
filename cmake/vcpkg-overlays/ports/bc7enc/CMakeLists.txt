cmake_minimum_required(VERSION 3.25)
project(bc7enc LANGUAGES CXX)

add_library(bc7enc STATIC bc7decomp.cpp bc7enc.cpp rgbcx.cpp)
target_include_directories(bc7enc PUBLIC "$<INSTALL_INTERFACE:include>")

install(TARGETS bc7enc EXPORT bc7encConfig ARCHIVE DESTINATION lib)
install(FILES bc7decomp.h bc7enc.h rgbcx.h DESTINATION include)
install(EXPORT bc7encConfig NAMESPACE bc7enc:: DESTINATION share/bc7enc)
