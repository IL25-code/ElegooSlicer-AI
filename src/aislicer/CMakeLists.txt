# SPDX-License-Identifier: AGPL-3.0-only
# AISlicer MCP core (docs/plan/02-architecture.md §10). Added from src/slic3r/CMakeLists.txt after
# libslic3r_gui exists.
#
# aislicer_core holds the parts that need no GUI (registry, schema validation, token, RPC server),
# so tests/aislicer links it without the GUI library. The GUI glue builds into libslic3r_gui.

add_library(aislicer_core STATIC
    Registry.cpp
    Registry.hpp
    RpcServer.cpp
    RpcServer.hpp
    Schema.cpp
    Schema.hpp
    Token.cpp
    Token.hpp
)
target_include_directories(aislicer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# <nlohmann/json.hpp>, as tests/filament_group does.
target_include_directories(aislicer_core SYSTEM PUBLIC ${CMAKE_SOURCE_DIR}/deps_src)
target_link_libraries(aislicer_core PUBLIC nlohmann_json boost_libs OpenSSL::Crypto)

target_sources(libslic3r_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Dispatcher.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Dispatcher.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AppTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/Tools.hpp
)
target_link_libraries(libslic3r_gui aislicer_core)
