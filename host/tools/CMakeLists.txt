# Test tools: Annex-B splitter + TCP helpers (static lib), maya-testsend, maya-testrecv.
find_package(Threads REQUIRED)
add_library(maya_tools_common STATIC common/annexb.cpp common/corrupt.cpp common/sock.cpp)
target_include_directories(maya_tools_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/common)
target_link_libraries(maya_tools_common PUBLIC maya_core maya_proto PRIVATE maya_warnings)

# Unit tests of the tool helpers live in maya_tests (globbed in the parent CMakeLists).
target_link_libraries(maya_tests PRIVATE maya_tools_common)
target_compile_definitions(maya_tests PRIVATE
    MAYA_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tests/data")

foreach(tool testsend testrecv)
    add_executable(maya-${tool} ${tool}/main.cpp)
    target_link_libraries(maya-${tool} PRIVATE maya_tools_common maya_core maya_proto
                                               maya_warnings Threads::Threads)
endforeach()
