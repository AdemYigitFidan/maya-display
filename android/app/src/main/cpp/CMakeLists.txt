cmake_minimum_required(VERSION 3.22)
project(mayaclient LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED MAYA_PROTOCOL_DIR)
  message(FATAL_ERROR "MAYA_PROTOCOL_DIR must point to the shared protocol/ directory")
endif()

file(GLOB MAYA_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")

add_library(mayaclient SHARED ${MAYA_SOURCES})
target_include_directories(mayaclient PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/core" "${MAYA_PROTOCOL_DIR}")
target_compile_options(mayaclient PRIVATE -O2 -Wall -Wextra -Werror)
target_link_libraries(mayaclient PRIVATE log android mediandk nativewindow EGL GLESv3)
