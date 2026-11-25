cmake_minimum_required(VERSION 3.28)
project(maya_client_native_tests LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT DEFINED MAYA_PROTOCOL_DIR)
  set(MAYA_PROTOCOL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../protocol")
endif()
get_filename_component(MAYA_PROTOCOL_DIR "${MAYA_PROTOCOL_DIR}" ABSOLUTE)

set(APP_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../app/src/main/cpp")
set(MAYA_GOLDEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../app/src/test/resources")

find_package(GTest REQUIRED)
enable_testing()

file(GLOB TEST_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.cpp")

# Android-independent sources that are linked in once they exist (tasks 4 and 5).
set(OPTIONAL_SOURCES "")
foreach(f net_reader.cpp control_client.cpp hello_caps.cpp)
  if(EXISTS "${APP_CPP_DIR}/${f}")
    list(APPEND OPTIONAL_SOURCES "${APP_CPP_DIR}/${f}")
  endif()
endforeach()

add_executable(maya_client_tests ${TEST_SOURCES} ${OPTIONAL_SOURCES})
target_include_directories(maya_client_tests PRIVATE
  "${APP_CPP_DIR}/core" "${APP_CPP_DIR}" "${MAYA_PROTOCOL_DIR}")
target_compile_definitions(maya_client_tests PRIVATE
  MAYA_GOLDEN_DIR="${MAYA_GOLDEN_DIR}")
target_compile_options(maya_client_tests PRIVATE -Wall -Wextra -Werror)
target_link_libraries(maya_client_tests PRIVATE GTest::gtest_main)

include(GoogleTest)
gtest_discover_tests(maya_client_tests)
