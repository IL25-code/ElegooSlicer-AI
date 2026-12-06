# SPDX-License-Identifier: AGPL-3.0-only
# AISlicer MCP core (docs/plan/02-architecture.md §10). Added from src/slic3r/CMakeLists.txt after
# libslic3r_gui exists.
#
# aislicer_core holds the parts that need no GUI (registry, schema validation, token, RPC server,
# path and prompt policies, the settings schema generated from libslic3r's print_config_def),
# so tests/aislicer links it without the GUI library. The GUI glue builds into libslic3r_gui.

add_library(aislicer_core STATIC
    Cc2Lan.cpp
    Cc2Lan.hpp
    GizmoLogic.cpp
    LayOnFace.cpp
    LayOnFace.hpp
    GizmoLogic.hpp
    PathPolicy.cpp
    PathPolicy.hpp
    PlateSettings.cpp
    PlateSettings.hpp
    PrinterLogic.cpp
    PrinterLogic.hpp
    PromptPolicy.cpp
    PromptPolicy.hpp
    Registry.cpp
    Registry.hpp
    RpcServer.cpp
    RpcServer.hpp
    Schema.cpp
    Schema.hpp
    SliceCompare.cpp
    SliceCompare.hpp
    SettingsSchema.cpp
    SettingsSchema.hpp
    Token.cpp
    Token.hpp
    WinSecurity.cpp
    WinSecurity.hpp
)
target_include_directories(aislicer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# <nlohmann/json.hpp>, as tests/filament_group does.
target_include_directories(aislicer_core SYSTEM PUBLIC ${CMAKE_SOURCE_DIR}/deps_src)
target_link_libraries(aislicer_core PUBLIC libslic3r nlohmann_json boost_libs OpenSSL::Crypto)
if (WIN32)
    # The static libcrypto uses the Windows certificate store; the app gets crypt32 through libcurl.
    target_link_libraries(aislicer_core PUBLIC crypt32)
endif ()

target_sources(libslic3r_gui PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/AutomationScope.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/AutomationScope.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Dispatcher.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Dispatcher.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EventHub.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EventHub.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/TabApply.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/render/CanvasCapture.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/AppTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ExportTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ModelAccess.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ModelAccess.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ModelTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/PaintTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/PartTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/PlateTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/PresetTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/PrinterTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/ProjectTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/RenderTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/SettingsTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/SliceTools.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/tools/Tools.hpp
)
target_link_libraries(libslic3r_gui aislicer_core)

