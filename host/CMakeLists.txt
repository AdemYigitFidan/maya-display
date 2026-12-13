cmake_minimum_required(VERSION 3.28)
project(maya_mirror_host VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MAYA_SANITIZE "Build with AddressSanitizer + UBSan" OFF)

# --- Shared protocol (INTERFACE target maya_proto, variable MAYA_PROTO_TEST_SOURCES) ---
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../protocol ${CMAKE_BINARY_DIR}/protocol)

# --- System libraries: located only, not linked yet ---
find_package(PkgConfig REQUIRED)
foreach(mod libdrm libva libva-drm libdrm_amdgpu xcb xcb-randr xcb-xfixes xcb-damage xcb-xinput libudev gio-2.0)
    string(MAKE_C_IDENTIFIER "${mod}" _id)
    pkg_check_modules(MAYA_${_id} REQUIRED IMPORTED_TARGET ${mod})
    message(STATUS "Found ${mod} ${MAYA_${_id}_VERSION}")
endforeach()

find_package(GTest REQUIRED)
include(GoogleTest)
enable_testing()

# --- Warnings / sanitizers ---
add_library(maya_warnings INTERFACE)
target_compile_options(maya_warnings INTERFACE
    -Wall -Wextra -Werror -Wconversion -Wsign-conversion)
if(MAYA_SANITIZE)
    target_compile_options(maya_warnings INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(maya_warnings INTERFACE -fsanitize=address,undefined)
endif()

# --- Core library ---
file(GLOB MAYA_CORE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/common/*.cpp)
add_library(maya_core STATIC ${MAYA_CORE_SOURCES})
target_include_directories(maya_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/common)
target_link_libraries(maya_core PUBLIC maya_proto PkgConfig::MAYA_libdrm PRIVATE maya_warnings)

# --- Hardware library (output / capture / clock) ---
file(GLOB MAYA_HW_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/output/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/capture/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/clock/*.cpp)
add_library(maya_hw STATIC ${MAYA_HW_SOURCES})
target_include_directories(maya_hw PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/output
    ${CMAKE_CURRENT_SOURCE_DIR}/src/capture
    ${CMAKE_CURRENT_SOURCE_DIR}/src/clock)
target_link_libraries(maya_hw
    PUBLIC maya_core PkgConfig::MAYA_xcb PkgConfig::MAYA_xcb_randr PkgConfig::MAYA_xcb_damage
         PkgConfig::MAYA_gio_2_0
    PRIVATE maya_warnings)

# --- Encode library (VA-API context, caps, encoder) ---
file(GLOB MAYA_ENCODE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/encode/*.cpp)
add_library(maya_encode STATIC ${MAYA_ENCODE_SOURCES})
target_include_directories(maya_encode PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/encode)
target_link_libraries(maya_encode
    PUBLIC maya_hw PkgConfig::MAYA_libva PkgConfig::MAYA_libva_drm PkgConfig::MAYA_libdrm_amdgpu
    PRIVATE maya_warnings)

# --- Transport library (adb client, sender, control, cursor, daemon logic; everything but main) ---
find_package(Threads REQUIRED)
file(GLOB MAYA_TRANSPORT_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/transport/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/control/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cursor/*.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/daemon/*.cpp)
list(FILTER MAYA_TRANSPORT_SOURCES EXCLUDE REGEX "/main\\.cpp$")
add_library(maya_transport STATIC ${MAYA_TRANSPORT_SOURCES})
target_include_directories(maya_transport PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/transport
    ${CMAKE_CURRENT_SOURCE_DIR}/src/control
    ${CMAKE_CURRENT_SOURCE_DIR}/src/cursor
    ${CMAKE_CURRENT_SOURCE_DIR}/src/daemon)
target_link_libraries(maya_transport
    PUBLIC maya_encode maya_hw PkgConfig::MAYA_xcb_xfixes PkgConfig::MAYA_xcb_xinput Threads::Threads
    PRIVATE maya_warnings)

# --- Daemon ---
add_executable(maya-hostd src/daemon/main.cpp)
target_compile_definitions(maya-hostd PRIVATE MAYA_VERSION="${PROJECT_VERSION}")
target_link_libraries(maya-hostd PRIVATE maya_transport maya_core maya_proto maya_warnings)

# --- Tests ---
file(GLOB MAYA_UNIT_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/test_*.cpp)
add_executable(maya_tests ${MAYA_PROTO_TEST_SOURCES} ${MAYA_UNIT_TESTS})
target_link_libraries(maya_tests PRIVATE maya_transport maya_encode maya_hw maya_core maya_proto maya_warnings GTest::gtest_main)
gtest_discover_tests(maya_tests PROPERTIES LABELS unit)

# --- Tools (testsend/testrecv, added in a later task) ---
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tools/CMakeLists.txt)
    add_subdirectory(tools)
endif()
# Integration tests (added in a later task).
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration/CMakeLists.txt)
    add_subdirectory(tests/integration)
endif()
# Hardware tests (label hw, excluded from default presets).
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/hw/CMakeLists.txt)
    add_subdirectory(tests/hw)
endif()
