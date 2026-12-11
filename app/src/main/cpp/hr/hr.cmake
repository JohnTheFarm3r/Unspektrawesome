# Builds the highlight recovery library:
#   include(<path to hr>/hr.cmake)
#   hr_add_library(<target> <path to glslc>)
# The shaders are compiled and embedded into the library at build time.
set(HR_ROOT "${CMAKE_CURRENT_LIST_DIR}")

function(hr_add_library target glslc)
    set(gen "${CMAKE_CURRENT_BINARY_DIR}/${target}_gen")
    file(GLOB srcs CONFIGURE_DEPENDS "${HR_ROOT}/shaders/*.comp")
    file(GLOB incs CONFIGURE_DEPENDS "${HR_ROOT}/shaders/*.glsl")
    set(spvs)
    foreach(src ${srcs})
        get_filename_component(name "${src}" NAME_WE)
        set(spv "${gen}/spv/${name}.spv")
        add_custom_command(OUTPUT "${spv}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${gen}/spv"
            COMMAND "${glslc}" --target-env=vulkan1.1 -fshader-stage=compute -O -Werror -I "${HR_ROOT}/shaders" -o "${spv}" "${src}"
            DEPENDS "${src}" ${incs}
            VERBATIM)
        list(APPEND spvs "${spv}")
    endforeach()
    string(REPLACE ";" "|" spv_list "${spvs}")
    add_custom_command(OUTPUT "${gen}/hr_spirv.h"
        COMMAND "${CMAKE_COMMAND}" "-DOUT=${gen}/hr_spirv.h" "-DINPUTS=${spv_list}" -P "${HR_ROOT}/embed_spirv.cmake"
        DEPENDS ${spvs} "${HR_ROOT}/embed_spirv.cmake"
        VERBATIM)
    add_library(${target} STATIC "${HR_ROOT}/hr.cpp" "${gen}/hr_spirv.h")
    target_include_directories(${target} PUBLIC "${HR_ROOT}" PRIVATE "${gen}")
    target_compile_features(${target} PUBLIC cxx_std_17)
endfunction()
