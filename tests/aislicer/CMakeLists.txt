# SPDX-License-Identifier: AGPL-3.0-only
# Unit tests for the AISlicer MCP core that need no GUI (src/aislicer/CMakeLists.txt, aislicer_core).
get_filename_component(_TEST_NAME ${CMAKE_CURRENT_LIST_DIR} NAME)
add_executable(${_TEST_NAME}_tests
    test_gizmo_logic.cpp
    test_path_policy.cpp
    test_plate_settings.cpp
    test_printer_logic.cpp
    test_prompt_policy.cpp
    test_rpc_server.cpp
    test_schema.cpp
    test_session_handover.cpp
    test_settings_schema.cpp
    test_slice_compare.cpp
)
target_link_libraries(${_TEST_NAME}_tests test_common aislicer_core Catch2::Catch2WithMain)
set_property(TARGET ${_TEST_NAME}_tests PROPERTY FOLDER "tests")

orcaslicer_copy_test_dlls()

orcaslicer_discover_tests(${_TEST_NAME}_tests)

# The tools themselves live in the GUI library, as slic3rutils_tests links it.
add_executable(${_TEST_NAME}_gui_tests test_tool_schemas.cpp)
if (MSVC)
    target_link_libraries(${_TEST_NAME}_gui_tests Setupapi.lib)
endif ()
target_link_libraries(${_TEST_NAME}_gui_tests test_common libslic3r_gui libslic3r Catch2::Catch2WithMain)
target_include_directories(${_TEST_NAME}_gui_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/aislicer)
target_compile_definitions(${_TEST_NAME}_gui_tests PRIVATE
    AISLICER_BUNDLED_TOOLS="${CMAKE_SOURCE_DIR}/tools/aislicer-mcp/tools.json")
set_property(TARGET ${_TEST_NAME}_gui_tests PROPERTY FOLDER "tests")
orcaslicer_discover_tests(${_TEST_NAME}_gui_tests)
