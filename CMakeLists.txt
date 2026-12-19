cmake_minimum_required(VERSION 3.20)
project(canoscan8000f CXX)
set(CMAKE_CXX_STANDARD 17)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)

add_library(cs8000f STATIC src/gl640.cpp src/canon_data.cpp src/asic.cpp src/scanner.cpp src/lamp.cpp src/motor.cpp src/shading.cpp src/scan.cpp)
target_include_directories(cs8000f PUBLIC src)
target_link_libraries(cs8000f PUBLIC PkgConfig::LIBUSB)
set_target_properties(cs8000f PROPERTIES POSITION_INDEPENDENT_CODE ON)

# C interface used by the Python app (ctypes)
add_library(cs8000f_c SHARED src/capi.cpp)
target_link_libraries(cs8000f_c PRIVATE cs8000f)

add_executable(probe tools/probe.cpp)
target_link_libraries(probe PkgConfig::LIBUSB)

add_executable(status tools/status.cpp)
target_link_libraries(status cs8000f)

add_executable(canon_data_test tests/canon_data_test.cpp)
target_link_libraries(canon_data_test cs8000f)

add_executable(replay_test tests/replay_test.cpp tests/replay.cpp)
target_include_directories(replay_test PRIVATE tests)
target_link_libraries(replay_test cs8000f)
