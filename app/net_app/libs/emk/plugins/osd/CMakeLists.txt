# plugins/osd/CMakeLists.txt — 将硬件 OSD 能力合入 OSD 款库目标 (emk_osd = 基础库 + OSD)
# 仅在 -DEMK_WITH_OSD=ON 时进入；运行期通过 dlopen 加载系统 MPP/RGA，绝不链接进 DT_NEEDED。

include(CheckIncludeFile)

target_sources(emk_osd PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include/emk/emk_osd.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osd_internal.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osd_font.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osd_core.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/osd_rk_mpp.c
)

if(EMK_BUILD_SHARED)
    target_compile_definitions(emk_osd
        PUBLIC  EMK_OSD_SHARED=1
        PRIVATE EMK_OSD_BUILDING=1
    )
endif()

target_include_directories(emk_osd
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(UNIX AND NOT APPLE)
    check_include_file("rockchip/rk_mpi.h" EMK_HAVE_RK_MPI_H)
    check_include_file("rga/im2d.h" EMK_HAVE_RGA_IM2D_H)
    if(EMK_HAVE_RK_MPI_H)
        target_compile_definitions(emk_osd PRIVATE EMK_HAVE_RK_MPI_H=1)
    endif()
    if(EMK_HAVE_RGA_IM2D_H)
        target_compile_definitions(emk_osd PRIVATE EMK_HAVE_RGA_IM2D_H=1)
    endif()
    find_package(Threads REQUIRED)
    target_link_libraries(emk_osd PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    target_compile_definitions(emk_osd PRIVATE _GNU_SOURCE=1)
endif()

install(FILES
    include/emk/emk_osd.h
    DESTINATION "include/emk"
    COMPONENT emk-osd
)
if(EXISTS "${PROJECT_SOURCE_DIR}/docs/osd.md")
    install(FILES
        "${PROJECT_SOURCE_DIR}/docs/osd.md"
        DESTINATION "share/doc/emk"
        COMPONENT emk-osd
    )
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/sample_multilang.ttf")
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/README.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/sample_multilang.ttf"
        DESTINATION "share/doc/emk/examples"
        COMPONENT emk-osd
    )
endif()

# OSD 款自动化测试套件 (emk_osd_test) 与实机演示程序 (osd_demo) — 直接输出到构建根目录
if(EMK_BUILD_DEMO AND EMK_NET STREQUAL "BSD")
    add_executable(emk_osd_test
        tests/osd_test.c
        ${PROJECT_SOURCE_DIR}/tests/test_sim.c
    )
    set_target_properties(emk_osd_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_include_directories(emk_osd_test PRIVATE
        ${PROJECT_SOURCE_DIR}/tests
        ${PROJECT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_definitions(emk_osd_test PRIVATE
        EMK_OSD_SAMPLE_TTF="${CMAKE_CURRENT_SOURCE_DIR}/examples/sample_multilang.ttf"
    )
    target_link_libraries(emk_osd_test PRIVATE emk_osd)
    if(UNIX AND NOT APPLE)
        if(EMK_HAVE_RK_MPI_H)
            target_compile_definitions(emk_osd_test PRIVATE EMK_HAVE_RK_MPI_H=1)
        endif()
        target_link_libraries(emk_osd_test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_definitions(emk_osd_test PRIVATE _GNU_SOURCE=1)
    endif()
    if(MSVC)
        target_compile_options(emk_osd_test PRIVATE /W3 /utf-8 $<$<NOT:$<CONFIG:Debug>>:/O1>)
        target_compile_definitions(emk_osd_test PRIVATE _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601)
    else()
        target_compile_options(emk_osd_test PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_options(emk_osd_test PRIVATE -Wl,--gc-sections)
    endif()

    add_executable(osd_demo
        demo/osd_demo.c
        ${PROJECT_SOURCE_DIR}/tests/test_sim.c
        ${PROJECT_SOURCE_DIR}/tests/test_http.c
        ${PROJECT_SOURCE_DIR}/tests/test_suite.c
    )
    set_target_properties(osd_demo PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_include_directories(osd_demo PRIVATE
        ${PROJECT_SOURCE_DIR}/tests
        ${PROJECT_SOURCE_DIR}/src
    )
    target_compile_definitions(osd_demo PRIVATE
        EMK_OSD_DEFAULT_TTF="${CMAKE_CURRENT_SOURCE_DIR}/examples/sample_multilang.ttf"
    )
    target_link_libraries(osd_demo PRIVATE emk_osd)
    if(EMK_MBEDTLS_TARGET)
        target_link_libraries(osd_demo PRIVATE ${EMK_MBEDTLS_TARGET})
    elseif(EMK_HAVE_MBEDTLS)
        target_include_directories(osd_demo PRIVATE ${MBEDTLS_INCLUDE_DIR})
        target_link_libraries(osd_demo PRIVATE
            ${MBEDTLS_LIBRARY} ${MBEDX509_LIBRARY} ${MBEDCRYPTO_LIBRARY})
    endif()
    if(NOT EMK_WEBRTC_EFFECTIVE)
        target_sources(osd_demo PRIVATE
            ${PROJECT_SOURCE_DIR}/src/srtp.c
            ${PROJECT_SOURCE_DIR}/src/stun.c
            ${PROJECT_SOURCE_DIR}/src/sdp.c
        )
    endif()
    if(UNIX AND NOT APPLE)
        if(EMK_HAVE_RK_MPI_H)
            target_compile_definitions(osd_demo PRIVATE EMK_HAVE_RK_MPI_H=1)
        endif()
        target_link_libraries(osd_demo PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
        target_compile_definitions(osd_demo PRIVATE _GNU_SOURCE=1)
    endif()
    if(MSVC)
        target_compile_options(osd_demo PRIVATE /W3 /utf-8 $<$<NOT:$<CONFIG:Debug>>:/O1>)
        target_compile_definitions(osd_demo PRIVATE _CRT_SECURE_NO_WARNINGS _WIN32_WINNT=0x0601)
    else()
        target_compile_options(osd_demo PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_link_options(osd_demo PRIVATE -Wl,--gc-sections)
    endif()
endif()
