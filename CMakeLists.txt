cmake_minimum_required(VERSION 3.25.0)

# Universal (Intel + Apple Silicon) on macOS; must be set before project().
if(APPLE OR CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
    set(CMAKE_OSX_ARCHITECTURES "x86_64;arm64" CACHE STRING "")
endif()

project(ChannelTap VERSION 1.1.1 LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
option(CHANNELTAP_MINIAUDIO "Use miniaudio on Windows too (only to test that code)" OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)   # never link into the system plugin folders
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)    # run by hand, so its output is seen
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VSTGUI_SUPPORT ON CACHE BOOL "" FORCE)
set(SMTG_USE_STATIC_CRT ON CACHE BOOL "" FORCE)        # no Visual C++ runtime needed by users
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded$<$<CONFIG:Debug>:Debug>)
set(VSTGUI_STANDALONE OFF CACHE BOOL "" FORCE)

# The SDK is downloaded unless VST3_SDK_ROOT points at a copy.
set(VST3_SDK_ROOT "" CACHE PATH "Folder of an existing VST3 SDK (empty = download it)")
set(sdk "${VST3_SDK_ROOT}")
if(sdk STREQUAL "")
    include(FetchContent)
    FetchContent_Declare(vst3sdk
        GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
        GIT_TAG 3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96 # v3.8.1_build_84
        GIT_SUBMODULES base cmake pluginterfaces public.sdk vstgui4
        GIT_PROGRESS ON
        SOURCE_SUBDIR do-not-add # it is added below, after the variables it needs are known
    )
    FetchContent_MakeAvailable(vst3sdk)
    set(sdk "${vst3sdk_SOURCE_DIR}")
endif()

add_subdirectory("${sdk}" sdk)
list(APPEND CMAKE_MODULE_PATH "${sdk}/cmake/modules")
include(SMTG_VST3_SDK)
set(SDK_ROOT "${sdk}")
set(public_sdk_SOURCE_DIR "${sdk}/public.sdk") # makes the SDK add its entry point

if(WIN32 AND NOT CHANNELTAP_MINIAUDIO)
    set(device_source source/device_wasapi.cpp)
    set(device_libs ole32 uuid)
else()
    set(device_source source/device_miniaudio.cpp third_party/miniaudio.h)
    if(WIN32)
        set(device_libs ole32 uuid)
    elseif(NOT APPLE)
        find_package(Threads REQUIRED)
        set(device_libs Threads::Threads ${CMAKE_DL_LIBS} m)
    endif()
endif()

smtg_add_vst3plugin(ChannelTap
    source/engine.h
    source/engine.cpp
    source/plugin.cpp
    ${device_source}
    "${sdk}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
)
target_link_libraries(ChannelTap PRIVATE sdk vstgui_support ${device_libs})
target_compile_definitions(ChannelTap PRIVATE CHANNELTAP_VERSION="${PROJECT_VERSION}")
if(WIN32)
    target_compile_definitions(ChannelTap PRIVATE UNICODE _UNICODE NOMINMAX)
elseif(NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(XCB REQUIRED IMPORTED_TARGET xcb cairo-xcb)
    target_sources(ChannelTap PRIVATE source/x11_cleanup.h source/x11_cleanup.cpp)
    target_link_libraries(ChannelTap PRIVATE PkgConfig::XCB)
else()
    smtg_target_set_bundle(ChannelTap
        BUNDLE_IDENTIFIER "io.github.aceblaze117.channeltap"
        COMPANY_NAME "ChannelTap"
    )
    # CMake's own template says APPL (an app); a plugin is a BNDL.
    set_target_properties(ChannelTap PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resource/Info.plist.in")
endif()

add_executable(engine_test test/engine_test.cpp source/engine.cpp ${device_source})
target_include_directories(engine_test PRIVATE source)
target_compile_definitions(engine_test PRIVATE NOMINMAX)
target_link_libraries(engine_test PRIVATE ${device_libs})
