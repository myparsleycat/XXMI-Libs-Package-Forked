cmake_minimum_required(VERSION 3.28)
project(XXMISafetyHook LANGUAGES C CXX)

include(FetchContent)
find_package(Git REQUIRED)

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")

FetchContent_Declare(zydis
    GIT_REPOSITORY https://github.com/zyantific/zydis.git
    GIT_TAG 569320ad3c4856da13b9dbf1f0d9e20bda63870e
    GIT_SUBMODULES dependencies/zycore
    UPDATE_DISCONNECTED TRUE
)
FetchContent_Declare(safetyhook
    GIT_REPOSITORY https://github.com/cursey/safetyhook.git
    GIT_TAG 8cad1a1d545dadfe2944377c35c9d3cb6218c9e2
    UPDATE_DISCONNECTED TRUE
)
FetchContent_MakeAvailable(safetyhook)

# FetchContent's patch stamp does not track changes to patch files.
set(safetyhook_patches reapply.patch execute-faults.patch)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${safetyhook_patches})
foreach(patch IN LISTS safetyhook_patches)
    set(patch_path "${CMAKE_CURRENT_SOURCE_DIR}/${patch}")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" apply --reverse --check "${patch_path}"
        WORKING_DIRECTORY "${safetyhook_SOURCE_DIR}"
        RESULT_VARIABLE reverse_check
        OUTPUT_QUIET ERROR_QUIET
    )
    if(NOT reverse_check STREQUAL "0")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" apply "${patch_path}"
            WORKING_DIRECTORY "${safetyhook_SOURCE_DIR}"
            COMMAND_ERROR_IS_FATAL ANY
        )
    endif()
endforeach()
