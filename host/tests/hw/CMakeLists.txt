# Hardware tests (label "hw"): excluded from the default test presets; run with
# `ctest --preset debug-hw`.
# The ctest TIMEOUT (300 s for maya_hw_tests: EnableDisableFiveCycles pays the 5 s re-enable cooldown, 180 s elsewhere) is above every internal wait so internal timeouts fire first;
# a ctest timeout / Ctrl-C / ASan abort kills the process without destructors and can strand
# the virtual output ON. Recovery (use the AMD card's connector, e.g. DP-5 = DisplayPort-4):
#   xrandr --output DisplayPort-4 --off
#   echo off > /sys/class/drm/cardN-DP-5/status     (cardN = AMD card, vendor 0x1002)
# Every hw test starts with a best-effort disable() so the next run begins from a known state. They need CAP_SYS_ADMIN (host/scripts/dev-setcap.sh).
# (hw_sanitizer_options.cpp bakes detect_leaks=0 into the binaries; the ENVIRONMENT property
# below is kept as a belt-and-braces for uncapped runs.)
# LeakSanitizer is disabled for the hw tests: setcap'd binaries are non-dumpable, so LSan's
# StopTheWorld fails ("does not work under ptrace") and turns the exit code non-zero.
# ASan/UBSan stay active; fd/GEM leaks are covered by HwCapture.NoFdLeak1000Captures.
add_executable(maya_capture_smoke capture_smoke.cpp hw_sanitizer_options.cpp)
target_compile_definitions(maya_capture_smoke PRIVATE
    MAYA_GEN_ACTIVITY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/gen_activity.sh")
target_link_libraries(maya_capture_smoke PRIVATE maya_hw maya_core maya_proto maya_warnings)

add_executable(maya_encode_smoke encode_smoke.cpp hw_sanitizer_options.cpp)
target_compile_definitions(maya_encode_smoke PRIVATE
    MAYA_GEN_ACTIVITY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/gen_activity.sh")
target_link_libraries(maya_encode_smoke PRIVATE maya_encode maya_hw maya_core maya_proto maya_warnings)

add_executable(maya_hw_tests test_hw.cpp test_encode_hw.cpp test_cursor_hw.cpp test_session_hw.cpp test_k14_hw.cpp hw_sanitizer_options.cpp)
target_compile_definitions(maya_hw_tests PRIVATE
    MAYA_GEN_ACTIVITY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/gen_activity.sh")
target_link_libraries(maya_hw_tests PRIVATE maya_tools_common maya_transport maya_encode maya_hw maya_core maya_proto maya_warnings GTest::gtest_main)
gtest_discover_tests(maya_hw_tests DISCOVERY_MODE PRE_TEST
    PROPERTIES LABELS hw TIMEOUT 300 RESOURCE_LOCK virtual_output
                    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")

add_test(NAME capture_smoke COMMAND maya_capture_smoke --idle-seconds 10 --scroll-seconds 10)
set_tests_properties(capture_smoke PROPERTIES LABELS hw TIMEOUT 180 RESOURCE_LOCK virtual_output
                    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")

add_test(NAME encode_smoke COMMAND maya_encode_smoke)
set_tests_properties(encode_smoke PROPERTIES LABELS hw TIMEOUT 240 RESOURCE_LOCK virtual_output
                    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")

# Subprocess hw tests: they run maya-hostd and maya-testrecv as real processes (hostd_proc.hpp).
# MAYA_SOAK_S shortens the soak (default 600; 60 for a quick run). Ports: MAYA_TEST_PORT_BASE
# (default 28183, never the production 27183/27184).
foreach(t hostd_local_10min backpressure)
    add_executable(maya_${t} ${t}.cpp hw_sanitizer_options.cpp)
    target_compile_definitions(maya_${t} PRIVATE
        MAYA_GEN_ACTIVITY_PATH="${CMAKE_CURRENT_SOURCE_DIR}/../../scripts/gen_activity.sh"
        MAYA_HOSTD_PATH="$<TARGET_FILE:maya-hostd>"
        MAYA_TESTRECV_PATH="$<TARGET_FILE:maya-testrecv>")
    target_link_libraries(maya_${t} PRIVATE maya_hw maya_core maya_proto maya_warnings GTest::gtest_main)
    add_dependencies(maya_${t} maya-hostd maya-testrecv)
endforeach()

add_test(NAME HostdLocal10Min COMMAND maya_hostd_local_10min)
set_tests_properties(HostdLocal10Min PROPERTIES LABELS hw TIMEOUT 900 RESOURCE_LOCK virtual_output
                    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
add_test(NAME Backpressure COMMAND maya_backpressure)
set_tests_properties(Backpressure PROPERTIES LABELS hw TIMEOUT 300 RESOURCE_LOCK virtual_output
                    ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
