# Hardware tests (label "hw"): excluded from the default test presets; run with
# `ctest --preset debug-hw`. They need CAP_SYS_ADMIN (host/scripts/dev-setcap.sh).
add_executable(maya_capture_smoke capture_smoke.cpp)
target_compile_definitions(maya_capture_smoke PRIVATE
    MAYA_GEN_ACTIVITY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/gen_activity.sh")
target_link_libraries(maya_capture_smoke PRIVATE maya_hw maya_core maya_proto maya_warnings)

add_executable(maya_hw_tests test_hw.cpp)
target_link_libraries(maya_hw_tests PRIVATE maya_hw maya_core maya_proto maya_warnings GTest::gtest_main)
gtest_discover_tests(maya_hw_tests DISCOVERY_MODE PRE_TEST
    PROPERTIES LABELS hw TIMEOUT 120 RESOURCE_LOCK virtual_output)

add_test(NAME capture_smoke COMMAND maya_capture_smoke --idle-seconds 10 --scroll-seconds 10)
set_tests_properties(capture_smoke PROPERTIES LABELS hw TIMEOUT 120 RESOURCE_LOCK virtual_output)
