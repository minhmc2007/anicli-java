cmake_minimum_required(VERSION 3.22.1)
project(anicli_fg LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_program(GLSLC glslc
        HINTS /usr/bin /usr/local/bin $ENV{GLSLC} ${ANDROID_NDK}/shader-tools/linux-x86_64)
if(NOT GLSLC)
    message(FATAL_ERROR "glslc not found; install shaderc/glslc or pass -DGLSLC=/path/to/glslc")
endif()
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(FG_ROOT ${CMAKE_CURRENT_SOURCE_DIR})
set(FG_GENERATED ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(FG_SHADER_FILES
        ${FG_ROOT}/shaders/preprocess.comp
        ${FG_ROOT}/shaders/classify.comp
        ${FG_ROOT}/shaders/global_motion.comp
        ${FG_ROOT}/shaders/tile_match.comp
        ${FG_ROOT}/shaders/flow_refine.comp
        ${FG_ROOT}/shaders/flow_confidence.comp
        ${FG_ROOT}/shaders/edge_filter.comp
        ${FG_ROOT}/shaders/occlusion.comp
        ${FG_ROOT}/shaders/synthesize.comp
        ${FG_ROOT}/shaders/present.comp)

add_custom_command(
        OUTPUT ${FG_GENERATED}/shaders_embedded.h
        COMMAND ${CMAKE_COMMAND} -E make_directory ${FG_GENERATED}
        COMMAND ${Python3_EXECUTABLE} ${FG_ROOT}/cmake/embed_shaders.py
                --glslc ${GLSLC}
                --shader-dir ${FG_ROOT}/shaders
                --output ${FG_GENERATED}/shaders_embedded.h
        DEPENDS ${FG_SHADER_FILES} ${FG_ROOT}/cmake/embed_shaders.py
        COMMENT "Compiling GLSL compute shaders to embedded SPIR-V"
        VERBATIM)
add_custom_target(anicli_fg_shaders DEPENDS ${FG_GENERATED}/shaders_embedded.h)

set(FG_CORE_SOURCES
        ${FG_ROOT}/src/timing.cpp
        ${FG_ROOT}/src/classifier.cpp
        ${FG_ROOT}/src/capabilities.cpp
        ${FG_ROOT}/src/vulkan_context.cpp
        ${FG_ROOT}/src/frame_input.cpp
        ${FG_ROOT}/src/output_swapchain.cpp
        ${FG_ROOT}/src/interpolator.cpp
        ${FG_ROOT}/src/engine.cpp)

add_library(anicli_fg SHARED
        ${FG_CORE_SOURCES}
        ${FG_ROOT}/src/jni/framegen_jni.cpp)
add_dependencies(anicli_fg anicli_fg_shaders)
target_include_directories(anicli_fg PRIVATE ${FG_ROOT}/include ${FG_GENERATED})
target_compile_definitions(anicli_fg PRIVATE VK_USE_PLATFORM_ANDROID_KHR=1)
target_compile_options(anicli_fg PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(anicli_fg PRIVATE vulkan android log)

# Test-only executable: arm64-v8a only and never packaged into the APK.
if(ANDROID_ABI STREQUAL "arm64-v8a" OR NOT ANDROID)
    add_executable(anicli_fg_tests
            ${FG_CORE_SOURCES}
            ${FG_ROOT}/tests/test_main.cpp
            ${FG_ROOT}/tests/test_engine_vulkan.cpp
            ${FG_ROOT}/tests/test_timing.cpp
            ${FG_ROOT}/tests/test_session.cpp
            ${FG_ROOT}/tests/test_math.cpp
            ${FG_ROOT}/tests/fixture.cpp
            ${FG_ROOT}/tests/report.cpp
            ${FG_ROOT}/tests/test_fixture.cpp
            ${FG_ROOT}/tests/quality_metrics.cpp
            ${FG_ROOT}/tests/test_quality_metrics.cpp)
    add_dependencies(anicli_fg_tests anicli_fg_shaders)
    target_include_directories(anicli_fg_tests PRIVATE
            ${FG_ROOT}/include ${FG_GENERATED} ${FG_ROOT}/tests)
    target_compile_definitions(anicli_fg_tests PRIVATE VK_USE_PLATFORM_ANDROID_KHR=1)
    target_link_options(anicli_fg_tests PRIVATE -static-libstdc++)
    target_compile_options(anicli_fg_tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(anicli_fg_tests PRIVATE vulkan android log)
endif()
