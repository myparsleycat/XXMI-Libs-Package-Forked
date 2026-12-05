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
    PATCH_COMMAND "${GIT_EXECUTABLE}" apply "${CMAKE_CURRENT_SOURCE_DIR}/reapply.patch"
)
FetchContent_MakeAvailable(safetyhook)
