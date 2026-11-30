cmake_minimum_required(VERSION 3.16)
project(emk VERSION 1.0.0.8 LANGUAGES C)

# 禁用 CMake 在 Visual Studio 解决方案中自动生成的 ZERO_CHECK / ALL_BUILD 伪项目
set(CMAKE_SUPPRESS_REGENERATION ON)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(EMK_WITH_RTSP "RTSP server and pull client" ON)
option(EMK_WITH_GB28181 "GB28181 device agent" ON)
option(EMK_WITH_WEBRTC "WebRTC ICE-lite playback, requires mbedtls" ON)
option(EMK_WITH_RECORD "Pre-record buffer and MP4/Annex-B recorder" ON)
option(EMK_USE_MBEDTLS "Link mbedtls for WebRTC DTLS-SRTP" ON)
option(EMK_REQUIRE_WEBRTC "Fail configure when DTLS-SRTP WebRTC is unavailable" OFF)
option(EMK_BUILD_DEMO "Build emk_demo and self-tests" ON)
option(EMK_BUILD_SHARED "Build library as a shared library" ON)
option(EMK_WITH_OSD "Build OSD edition library (libemk_osd = base forwarding/playback + hardware OSD)" OFF)
set(EMK_INSTALL_LIBDIR "lib" CACHE STRING "EMK runtime library install directory")
set(EMK_NET "BSD" CACHE STRING "Network port: BSD, LWIP or NONE")
set_property(CACHE EMK_NET PROPERTY STRINGS BSD LWIP NONE)

# ---------------------------------------------------------------------------
# 1. 第三方库项目 (mbedtls — 合并 crypto / x509 / tls 为单一静态库目标)
# ---------------------------------------------------------------------------
set(EMK_HAVE_MBEDTLS 0)
set(EMK_WEBRTC_EFFECTIVE 0)
set(EMK_MBEDTLS_TARGET "")
set(EMK_MBEDTLS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.deps/mbedtls-2.28.9")

if(EMK_WITH_WEBRTC AND EMK_USE_MBEDTLS AND EXISTS "${EMK_MBEDTLS_ROOT}/library/ssl_tls.c")
    file(GLOB MBEDTLS_SRCS "${EMK_MBEDTLS_ROOT}/library/*.c")
    add_library(mbedtls STATIC ${MBEDTLS_SRCS})
    set_target_properties(mbedtls PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_include_directories(mbedtls
        PUBLIC  "${EMK_MBEDTLS_ROOT}/include"
        PRIVATE "${EMK_MBEDTLS_ROOT}/library"
                "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    # 裁剪项在 src/emk_mbedtls_config.h。宏值必须带引号，mbedtls 用 #include MBEDTLS_CONFIG_FILE。
    target_compile_definitions(mbedtls PUBLIC "MBEDTLS_CONFIG_FILE=\"emk_mbedtls_config.h\"")
    if(MSVC)
        target_compile_options(mbedtls PRIVATE /W0 /utf-8)
        target_compile_definitions(mbedtls PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(mbedtls PRIVATE -w -fbuiltin -ffunction-sections -fdata-sections)
    endif()
    if(WIN32)
        target_link_libraries(mbedtls PUBLIC ws2_32)
    endif()
    set(EMK_MBEDTLS_TARGET mbedtls)
    set(EMK_HAVE_MBEDTLS 1)
    set(EMK_WEBRTC_EFFECTIVE 1)
elseif(EMK_WITH_WEBRTC AND EMK_USE_MBEDTLS)
    find_path(MBEDTLS_INCLUDE_DIR mbedtls/ssl.h)
    find_library(MBEDTLS_LIBRARY mbedtls)
    find_library(MBEDX509_LIBRARY mbedx509)
    find_library(MBEDCRYPTO_LIBRARY mbedcrypto)
    if(MBEDTLS_INCLUDE_DIR AND MBEDTLS_LIBRARY AND MBEDX509_LIBRARY AND MBEDCRYPTO_LIBRARY)
        set(EMK_HAVE_MBEDTLS 1)
        set(EMK_WEBRTC_EFFECTIVE 1)
    endif()
endif()
if(EMK_REQUIRE_WEBRTC AND NOT EMK_WEBRTC_EFFECTIVE)
    message(FATAL_ERROR
        "EMK WebRTC is required but mbedTLS with DTLS-SRTP was not found")
endif()

# ---------------------------------------------------------------------------
# 2. 两款独立发行库配置：
#    - 默认 (EMK_WITH_OSD=OFF) -> 基础款 libemk（仅包含视频流转发、播放与基础能力）
#    - 开启 (EMK_WITH_OSD=ON)  -> OSD 款 libemk_osd（完整包含基础库 + 硬件编解码 OSD 功能）
# ---------------------------------------------------------------------------
if(EMK_BUILD_SHARED)
    set(EMK_LIBRARY_TYPE SHARED)
else()
    set(EMK_LIBRARY_TYPE STATIC)
endif()

if(EMK_WITH_OSD)
    set(EMK_CORE_TARGET emk_osd)
    set(EMK_INSTALL_COMPONENT emk-osd)
else()
    set(EMK_CORE_TARGET emk)
    set(EMK_INSTALL_COMPONENT emk)
endif()

add_library(${EMK_CORE_TARGET} ${EMK_LIBRARY_TYPE}
    include/emk/emk.h
    include/emk/emk_net.h
    src/internal.h
    src/core.c
    src/crypto.c
    src/media.c
    src/record.c
    src/ps.c
    src/rtsp_server.c
    src/rtsp_client.c
    src/gb28181.c
    src/server.c
)
if(EMK_NET STREQUAL "NONE")
    target_sources(${EMK_CORE_TARGET} PRIVATE src/net_none.c)
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_NET_NONE=1)
elseif(EMK_NET STREQUAL "LWIP")
    target_sources(${EMK_CORE_TARGET} PRIVATE src/net_bsd.c)
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_NET_LWIP=1)
else()
    target_sources(${EMK_CORE_TARGET} PRIVATE src/net_bsd.c)
    if(NOT WIN32)
        target_compile_definitions(${EMK_CORE_TARGET} PRIVATE _POSIX_C_SOURCE=200112L)
    endif()
endif()
if(EMK_WEBRTC_EFFECTIVE)
    target_sources(${EMK_CORE_TARGET} PRIVATE src/srtp.c src/stun.c src/sdp.c src/dtls.c src/webrtc.c)
endif()

target_include_directories(${EMK_CORE_TARGET}
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

function(emk_flag name)
    if(${name})
        target_compile_definitions(${EMK_CORE_TARGET} PUBLIC ${name}=1)
    else()
        target_compile_definitions(${EMK_CORE_TARGET} PUBLIC ${name}=0)
    endif()
endfunction()

emk_flag(EMK_WITH_RTSP)
emk_flag(EMK_WITH_GB28181)
emk_flag(EMK_WITH_RECORD)
emk_flag(EMK_WITH_OSD)
if(EMK_WEBRTC_EFFECTIVE)
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_WITH_WEBRTC=1 EMK_HAVE_MBEDTLS=1)
    if(EMK_MBEDTLS_TARGET)
        target_link_libraries(${EMK_CORE_TARGET} PRIVATE ${EMK_MBEDTLS_TARGET})
        message(STATUS "emk WebRTC DTLS: ${EMK_MBEDTLS_ROOT}")
    else()
        target_include_directories(${EMK_CORE_TARGET} PRIVATE ${MBEDTLS_INCLUDE_DIR})
        target_link_libraries(${EMK_CORE_TARGET} PUBLIC ${MBEDTLS_LIBRARY} ${MBEDX509_LIBRARY} ${MBEDCRYPTO_LIBRARY})
        message(STATUS "emk WebRTC DTLS: ${MBEDTLS_LIBRARY}")
    endif()
else()
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_WITH_WEBRTC=0 EMK_HAVE_MBEDTLS=0)
    if(EMK_WITH_WEBRTC)
        message(STATUS "emk WebRTC left out: mbedtls with DTLS-SRTP was not found")
    endif()
endif()

if(DEFINED EMK_MAX_POLL)
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_MAX_POLL=${EMK_MAX_POLL})
endif()
if(DEFINED EMK_MAX_TIMER)
    target_compile_definitions(${EMK_CORE_TARGET} PUBLIC EMK_MAX_TIMER=${EMK_MAX_TIMER})
endif()

if(WIN32)
    target_link_libraries(${EMK_CORE_TARGET} PUBLIC ws2_32 bcrypt)
    target_compile_definitions(${EMK_CORE_TARGET} PRIVATE _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601)
endif()

if(MSVC)
    target_compile_options(${EMK_CORE_TARGET} PRIVATE /W3 /utf-8
        $<$<NOT:$<CONFIG:Debug>>:/O1>)
else()
    target_compile_options(${EMK_CORE_TARGET} PRIVATE -Wall -Wextra -Wshadow -Wno-unused-parameter
                           -fbuiltin -ffunction-sections -fdata-sections)
    if(EMK_BUILD_SHARED AND NOT APPLE)
        target_link_options(${EMK_CORE_TARGET} PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL)
    endif()
endif()

# 若显式开启 OSD 款 (-DEMK_WITH_OSD=ON)，将硬件 OSD 模块编入 libemk_osd 并构建 OSD 测试/演示
if(EMK_WITH_OSD)
    add_subdirectory(plugins/osd)
endif()

install(TARGETS ${EMK_CORE_TARGET}
    RUNTIME DESTINATION "bin" COMPONENT ${EMK_INSTALL_COMPONENT}
    LIBRARY DESTINATION "${EMK_INSTALL_LIBDIR}" COMPONENT ${EMK_INSTALL_COMPONENT}
    ARCHIVE DESTINATION "${EMK_INSTALL_LIBDIR}" COMPONENT ${EMK_INSTALL_COMPONENT}
)
install(FILES
    include/emk/emk.h
    include/emk/emk_net.h
    DESTINATION "include/emk"
    COMPONENT ${EMK_INSTALL_COMPONENT}
)

# ---------------------------------------------------------------------------
# 3. 测试与演示项目 (emk_demo — 包含网页控制台与接口测试套件)
# ---------------------------------------------------------------------------
if(EMK_BUILD_DEMO AND EMK_NET STREQUAL "BSD")
    add_executable(emk_demo
        tests/test_main.c
        tests/test_sim.h
        tests/test_sim.c
        tests/test_http.h
        tests/test_http.c
        tests/test_page.h
        tests/test_suite.h
        tests/test_suite.c
    )
    target_include_directories(emk_demo PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(emk_demo PRIVATE ${EMK_CORE_TARGET})
    if(EMK_WITH_OSD)
        target_compile_definitions(emk_demo PRIVATE
            EMK_OSD_DEFAULT_TTF="${CMAKE_CURRENT_SOURCE_DIR}/plugins/osd/examples/sample_multilang.ttf"
        )
        if(UNIX AND NOT APPLE)
            include(CheckIncludeFile)
            check_include_file("rockchip/rk_mpi.h" EMK_DEMO_RK_MPI_H)
            if(EMK_DEMO_RK_MPI_H)
                target_compile_definitions(emk_demo PRIVATE EMK_HAVE_RK_MPI_H=1)
            endif()
            target_link_libraries(emk_demo PRIVATE ${CMAKE_DL_LIBS})
        endif()
    endif()
    if(EMK_MBEDTLS_TARGET)
        target_link_libraries(emk_demo PRIVATE ${EMK_MBEDTLS_TARGET})
    elseif(EMK_HAVE_MBEDTLS)
        target_include_directories(emk_demo PRIVATE ${MBEDTLS_INCLUDE_DIR})
        target_link_libraries(emk_demo PRIVATE
            ${MBEDTLS_LIBRARY} ${MBEDX509_LIBRARY} ${MBEDCRYPTO_LIBRARY})
    endif()
    if(NOT EMK_WEBRTC_EFFECTIVE)
        target_sources(emk_demo PRIVATE src/srtp.c src/stun.c src/sdp.c)
    endif()
    if(MSVC)
        target_compile_options(emk_demo PRIVATE /W3 /utf-8
            $<$<NOT:$<CONFIG:Debug>>:/O1>)
        target_compile_definitions(emk_demo PRIVATE _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601)
    else()
        target_compile_options(emk_demo PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_options(emk_demo PRIVATE -Wl,--gc-sections)
        if(NOT WIN32)
            target_compile_definitions(emk_demo PRIVATE _POSIX_C_SOURCE=200112L)
        endif()
    endif()

    set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT emk_demo)
endif()
