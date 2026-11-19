# SPDX-License-Identifier: AGPL-3.0-only
# Unit tests for the AISlicer MCP core that need no GUI (src/aislicer/CMakeLists.txt, aislicer_core).
get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)
add_executable(${_TEST_NAME}_tests
    test_schema.cpp
    test_rpc_server.cpp
)
target_link_libraries(${_TEST_NAME}_tests test_common aislicer_core Catch2::Catch2WithMain)
set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

orcaslicer_copy_test_dlls()

orcaslicer_discover_tests(${_TEST_NAME}_tests)
