cmake_minimum_required(VERSION 3.10)

project(net_app_mcp C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(APP_SHARED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../shared" CACHE PATH "Shared application source root")
get_filename_component(APP_SHARED_ROOT "${APP_SHARED_ROOT}" ABSOLUTE)
set(APP_SHARED_LIBS_ROOT "${APP_SHARED_ROOT}/libs")
option(NET_APP_MCP_WITH_CURL "Use libcurl for production net_app HTTP calls" ${CMAKE_CROSSCOMPILING})

set(NET_APP_MCP_CORE_SOURCES
  config/config.cpp
  mcp/json.cpp
  mcp/security.cpp
  mcp/service.cpp
  net_app/backend.cpp
  net_app/health.cpp
  net_app/http_client.cpp
  platform/async_executor.cpp
  rtp/alarm_buffer.cpp
  rtp/alarm_client.cpp
  rtp/alarm_parser.cpp
  tools/registry.cpp
  ${APP_SHARED_LIBS_ROOT}/json/cJSON.c
  ${APP_SHARED_LIBS_ROOT}/log/log.c
)
if(WIN32)
  list(APPEND NET_APP_MCP_CORE_SOURCES platform/time_util_compat.c)
else()
  list(APPEND NET_APP_MCP_CORE_SOURCES ${APP_SHARED_LIBS_ROOT}/time/time_util.c)
endif()
if(NET_APP_MCP_WITH_CURL)
  list(APPEND NET_APP_MCP_CORE_SOURCES net_app/curl_http_client.cpp)
endif()

add_library(net_app_mcp_core STATIC ${NET_APP_MCP_CORE_SOURCES})
target_include_directories(net_app_mcp_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${APP_SHARED_ROOT}
  ${APP_SHARED_LIBS_ROOT}
  ${APP_SHARED_LIBS_ROOT}/json
  ${APP_SHARED_LIBS_ROOT}/log
  ${APP_SHARED_LIBS_ROOT}/time
  ${APP_SHARED_LIBS_ROOT}/mongoose
)
target_compile_definitions(net_app_mcp_core PUBLIC
  _GNU_SOURCE
  APP_DEFAULT_LOG_PATH="/tmp/net_app_mcp.log"
  APP_LOG_NAME="net_app_mcp"
)
find_package(Threads REQUIRED)
target_link_libraries(net_app_mcp_core PUBLIC Threads::Threads)

if(NET_APP_MCP_WITH_CURL)
  find_package(CURL REQUIRED)
  target_compile_definitions(net_app_mcp_core PUBLIC NET_APP_MCP_WITH_CURL=1)
  target_include_directories(net_app_mcp_core PUBLIC ${CURL_INCLUDE_DIRS})
  target_link_libraries(net_app_mcp_core PUBLIC ${CURL_LIBRARIES})
endif()

add_executable(net_app_mcp
  main.cpp
  ${APP_SHARED_LIBS_ROOT}/mongoose/mongoose.c
)
target_compile_definitions(net_app_mcp PRIVATE
  MG_ENABLE_PACKED_FS=0
  MG_MAX_RECV_SIZE=1048576
)
target_link_libraries(net_app_mcp PRIVATE net_app_mcp_core)
if(WIN32)
  target_link_libraries(net_app_mcp_core PUBLIC ws2_32)
endif()

install(TARGETS net_app_mcp RUNTIME DESTINATION bin)

include(CTest)
if(BUILD_TESTING)
  add_executable(test_protocol
    tests/test_protocol.cpp
    ${APP_SHARED_LIBS_ROOT}/mongoose/mongoose.c
  )
  target_link_libraries(test_protocol PRIVATE net_app_mcp_core)
  add_test(NAME protocol COMMAND test_protocol)

  add_executable(test_async_executor
    tests/test_async_executor.cpp
  )
  target_link_libraries(test_async_executor PRIVATE net_app_mcp_core)
  add_test(NAME async_executor COMMAND test_async_executor)

  add_executable(test_alarm_parser
    tests/test_alarm_parser.cpp
  )
  target_link_libraries(test_alarm_parser PRIVATE net_app_mcp_core)
  add_test(NAME alarm_parser COMMAND test_alarm_parser)

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME http_integration
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_integration.py
        $<TARGET_FILE:net_app_mcp>)
    set_tests_properties(http_integration PROPERTIES TIMEOUT 30)
  endif()
endif()
