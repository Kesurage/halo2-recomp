# The hub on its own: cmake -B build && cmake --build build  ->  build/lcd-hub (Linux; the Pi's LCD HAT).
# A game server's build uses lcdserverhub.cmake instead (see README.md).
cmake_minimum_required(VERSION 3.16)
project(lcdserverhub C)
set(CMAKE_C_STANDARD 11)
include(${CMAKE_CURRENT_SOURCE_DIR}/lcdserverhub.cmake)
install(TARGETS lcd-hub DESTINATION bin)
