cmake_minimum_required(VERSION 3.20)
project(canoscan8000f CXX)
set(CMAKE_CXX_STANDARD 17)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)

add_library(cs8000f STATIC src/gl640.cpp)
target_include_directories(cs8000f PUBLIC src)
target_link_libraries(cs8000f PUBLIC PkgConfig::LIBUSB)

add_executable(probe tools/probe.cpp)
target_link_libraries(probe PkgConfig::LIBUSB)

add_executable(status tools/status.cpp)
target_link_libraries(status cs8000f)
