# SPDX-License-Identifier: Apache-2.0 OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

treeland_add_protocol_test(
    NAME wlr_output_management_unstable_v1
    XML "${WLR_PROTOCOLS_DATADIR}/unstable/wlr-output-management-unstable-v1.xml"
    SETUP "${CMAKE_CURRENT_SOURCE_DIR}/setup.cpp"
    CLIENT "${CMAKE_CURRENT_SOURCE_DIR}/wlr-output-management-unstable-v1.c"
)

set(output_management_test test_wlr_output_management_unstable_v1)
get_test_property(${output_management_test} ENVIRONMENT output_management_env)
get_test_property(${output_management_test} ENVIRONMENT_MODIFICATION output_management_env_modifications)
foreach(output_count IN ITEMS 3 4)
    set(variant ${output_management_test}_${output_count}_outputs)
    add_test(NAME ${variant} COMMAND ${output_management_test})
    set_tests_properties(${variant} PROPERTIES
        ENVIRONMENT "${output_management_env};TREELAND_TEST_OUTPUT_COUNT=${output_count}"
        ENVIRONMENT_MODIFICATION "${output_management_env_modifications}"
        LABELS "protocols"
        SKIP_REGULAR_EXPRESSION "SKIP   :"
        SKIP_RETURN_CODE 77
        TIMEOUT 30
    )
endforeach()
