# Stand-in for the SDL2 CMake package when the toolkit is built on SDL3 (-DXBOXRECOMP_SDL3=ON, the Linux game).
# The toolkit's libraries call find_package(SDL2) and link SDL2::SDL2; here that target is SDL3, with
# XBOXRECOMP_SDL3=1 so the SDL sources (apu_sdl3.c, keyboard_sdl.c) take their SDL3 code. SDL2 and SDL3 export
# the same function names with different signatures, so a process links only one of them.
if(NOT TARGET SDL2::SDL2)
    find_package(SDL3 REQUIRED CONFIG)
    add_library(SDL2::SDL2 INTERFACE IMPORTED)
    set_target_properties(SDL2::SDL2 PROPERTIES
        INTERFACE_LINK_LIBRARIES SDL3::SDL3
        INTERFACE_COMPILE_DEFINITIONS XBOXRECOMP_SDL3=1)
endif()
set(SDL2_FOUND TRUE)
