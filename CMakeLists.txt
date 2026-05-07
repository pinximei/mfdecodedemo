cmake_minimum_required(VERSION 3.20)
project(WinHardDecode LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
    add_compile_options(/W3 /utf-8 /EHsc)
    add_definitions(-DUNICODE -D_UNICODE -DNOMINMAX -DWIN32_LEAN_AND_MEAN)
endif()

set(SOURCES
    src/main.cpp
    src/MFDecoder.cpp
    src/D3D11Renderer.cpp
    src/AudioPlayer.cpp
    src/UI.cpp
    src/DebugLog.cpp
)

set(HEADERS
    src/MFDecoder.h
    src/D3D11Renderer.h
    src/AudioPlayer.h
    src/UI.h
    src/Common.h
)

add_executable(WinHardDecode WIN32 ${SOURCES} ${HEADERS})

target_link_libraries(WinHardDecode PRIVATE
    d3d11
    dxgi
    d3dcompiler
    d2d1
    dwrite
    mf
    mfplat
    mfreadwrite
    mfuuid
    ole32
    uuid
    comdlg32
    comctl32
    user32
    gdi32
    winmm
    avrt
    ksuser
    propsys
)

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT WinHardDecode)
