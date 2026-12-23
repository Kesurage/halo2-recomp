# The same math results on every system (README.md here). Sets:
#   H2_COREMATH_OBJECTS  what to link
#   H2_COREMATH_HEADER   the header the generated game code (and only that) includes first
set(_cm_dir ${CMAKE_CURRENT_LIST_DIR})
set(_cm_names sin cos tan atan2 log2 expm1)
set(H2_COREMATH_OBJECTS "")
set(H2_COREMATH_HEADER "")
if(MSVC)
    find_program(H2_CLANG_CL clang-cl PATHS
        "$ENV{VCINSTALLDIR}Tools/Llvm/x64/bin"
        "${CMAKE_GENERATOR_INSTANCE}/VC/Tools/Llvm/x64/bin"
        "C:/Program Files/LLVM/bin")
    if(H2_CLANG_CL)
        foreach(_n ${_cm_names})
            set(_o ${CMAKE_BINARY_DIR}/coremath/cm_${_n}.obj)
            add_custom_command(OUTPUT ${_o}
                COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/coremath
                COMMAND ${H2_CLANG_CL} /nologo /c /O2 /Zl -w -ffp-contract=off /Fo${_o} ${_cm_dir}/cm_${_n}.c
                DEPENDS ${_cm_dir}/cm_${_n}.c ${_cm_dir}/tint.h VERBATIM)
            list(APPEND H2_COREMATH_OBJECTS ${_o})
        endforeach()
    else()
        message(WARNING "clang-cl not found (Visual Studio Installer: \"C++ Clang tools for Windows\"). The game is "
            "built on the Windows math library: System Link with Linux and Android is less certain.")
    endif()
else()
    add_library(h2_coremath OBJECT)
    foreach(_n ${_cm_names})
        target_sources(h2_coremath PRIVATE ${_cm_dir}/cm_${_n}.c)
    endforeach()
    target_compile_options(h2_coremath PRIVATE -O2 -w -ffp-contract=off)
    set_target_properties(h2_coremath PROPERTIES POSITION_INDEPENDENT_CODE ON)
    set(H2_COREMATH_OBJECTS $<TARGET_OBJECTS:h2_coremath>)
endif()
if(H2_COREMATH_OBJECTS)
    set(H2_COREMATH_HEADER ${_cm_dir}/coremath.h)
endif()
