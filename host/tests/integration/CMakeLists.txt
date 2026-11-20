add_test(NAME roundtrip
         COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/roundtrip.sh
                 $<TARGET_FILE:maya-testsend> $<TARGET_FILE:maya-testrecv>
                 ${CMAKE_CURRENT_SOURCE_DIR}/../data/short_1472x920.hevc)
set_tests_properties(roundtrip PROPERTIES LABELS unit TIMEOUT 120 RESOURCE_LOCK roundtrip_ports)
