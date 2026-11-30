cmake_minimum_required(VERSION 3.25.0)
project(ChannelTap VERSION 1.0.0 LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "ChannelTap is Windows-only (it uses WASAPI and Win32).")
endif()

set(CMAKE_CXX_STANDARD 17)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)   # never link into the system plugin folders
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)    # run by hand, so its output is seen
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_USE_STATIC_CRT ON CACHE BOOL "" FORCE)        # no Visual C++ runtime needed by users
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded$<$<CONFIG:Debug>:Debug>)

# The SDK is downloaded unless VST3_SDK_ROOT points at a copy.
set(VST3_SDK_ROOT "" CACHE PATH "Folder of an existing VST3 SDK (empty = download it)")
set(sdk "${VST3_SDK_ROOT}")
if(sdk STREQUAL "")
    include(FetchContent)
    FetchContent_Declare(vst3sdk
        GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
        GIT_TAG 3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96 # v3.8.1_build_84
        GIT_SUBMODULES base cmake pluginterfaces public.sdk
        GIT_PROGRESS ON
        SOURCE_SUBDIR do-not-add # it is added below, after the variables it needs are known
    )
    FetchContent_MakeAvailable(vst3sdk)
    set(sdk "${vst3sdk_SOURCE_DIR}")
endif()

add_subdirectory("${sdk}" sdk)
list(APPEND CMAKE_MODULE_PATH "${sdk}/cmake/modules")
include(SMTG_VST3_SDK)
set(public_sdk_SOURCE_DIR "${sdk}/public.sdk") # makes the SDK add its dllmain.cpp

smtg_add_vst3plugin(ChannelTap
    source/engine.h
    source/engine.cpp
    source/plugin.cpp
    "${sdk}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
    "${sdk}/public.sdk/source/common/pluginview.cpp"
)
target_link_libraries(ChannelTap PRIVATE sdk ole32 comdlg32 comctl32 uuid)
target_compile_definitions(ChannelTap PRIVATE UNICODE _UNICODE NOMINMAX)

add_executable(engine_test test/engine_test.cpp source/engine.cpp)
target_include_directories(engine_test PRIVATE source)
target_compile_definitions(engine_test PRIVATE NOMINMAX)
target_link_libraries(engine_test PRIVATE ole32 uuid)
