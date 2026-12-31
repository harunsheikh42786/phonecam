cmake_minimum_required(VERSION 3.20)
project(PhoneCamVirtualCam LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "PhoneCamVirtualCam targets Windows 11 only.")
endif()

add_compile_definitions(UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

# 1. Media Foundation COM Source DLL loaded by Windows 11 Frame Server
add_library(PhoneCamVirtualCam SHARED
    src/dllmain.cpp
    src/media_source.cpp
    src/PhoneCamVirtualCam.def
)
target_link_libraries(PhoneCamVirtualCam PRIVATE
    mf
    mfplat
    mfuuid
    mfsensorgroup
    ole32
    oleaut32
    advapi32
    uuid
)

# 2. Small registration helper exe calling MFCreateVirtualCamera (run elevated once)
add_executable(PhoneCamVCamTool
    src/vcam_tool.cpp
)
target_link_libraries(PhoneCamVCamTool PRIVATE
    mf
    mfplat
    mfuuid
    mfsensorgroup
    ole32
    advapi32
)
