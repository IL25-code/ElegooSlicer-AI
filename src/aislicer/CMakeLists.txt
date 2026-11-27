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
    elegoo/CloudAccount.cpp
    elegoo/CloudAccount.hpp
    elegoo/CloudService.hpp
    GizmoLogic.cpp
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
    ${CMAKE_CURRENT_SOURCE_DIR}/elegoo/ElegooCloud.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/elegoo/ElegooCloudHost.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/elegoo/ElegooCloudHost.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/elegoo/SdkCloudService.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/elegoo/SignInDialog.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EventHub.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/EventHub.hpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/Service.hpp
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

# Elegoo account printing (docs/plan/DECISIONS.md #24) through Elegoo's elegoo-link SDK, built by
# deps/elegoolink with its cloud features. Its Agora RTM library is closed and never committed: the
# deps build installs it into the prefix, and src/CMakeLists.txt copies it next to the app. Off, the
# connection type exists but every call says the build has no cloud support. macOS is not set up.
if (APPLE)
    set(_aislicer_cloud_default OFF)
else ()
    set(_aislicer_cloud_default ON)
endif ()
option(AISLICER_ELEGOO_CLOUD "Elegoo account printing with the elegoo-link SDK" ${_aislicer_cloud_default})
if (AISLICER_ELEGOO_CLOUD)
    set(ENABLE_CLOUD_FEATURES ON) # makes elegoolink-config.cmake find CURL and OpenSSL
    find_package(elegoolink CONFIG REQUIRED)
    # The SDK's headers hide the cloud API unless ENABLE_CLOUD_FEATURES is defined; only
    # elegoo/SdkCloudService.cpp includes them.
    target_compile_definitions(libslic3r_gui PRIVATE AISLICER_ELEGOO_CLOUD ENABLE_CLOUD_FEATURES)
    target_link_libraries(libslic3r_gui elegoolink::elegoolink)
    if (WIN32)
        # Loaded on the first cloud call, so programs that link libslic3r_gui without it (tests)
        # still start.
        target_link_options(libslic3r_gui INTERFACE "/DELAYLOAD:agora_rtm_sdk.dll")
        target_link_libraries(libslic3r_gui delayimp)
        set(_aislicer_runtime ${ELEGOOLINK_BIN_DIR}/agora_rtm_sdk.dll ${ELEGOOLINK_BIN_DIR}/libaosl.dll)
    else ()
        # The installed copies, not the SDK source tree the exported target names. The Agora library
        # needs libaosl.so but has no RUNPATH, and an executable's RUNPATH does not reach its
        # libraries' own dependencies, so the executable is made to need libaosl.so itself.
        get_target_property(_elegoolink_libs elegoolink::elegoolink INTERFACE_LINK_LIBRARIES)
        list(FILTER _elegoolink_libs EXCLUDE REGEX "thirdparty/agora/")
        set_target_properties(elegoolink::elegoolink PROPERTIES INTERFACE_LINK_LIBRARIES "${_elegoolink_libs}")
        target_link_libraries(libslic3r_gui ${ELEGOOLINK_BIN_DIR}/libagora_rtm_sdk.so -Wl,--no-as-needed
                              ${ELEGOOLINK_BIN_DIR}/libaosl.so -Wl,--as-needed)
        set(_aislicer_runtime ${ELEGOOLINK_BIN_DIR}/libagora_rtm_sdk.so ${ELEGOOLINK_BIN_DIR}/libaosl.so)
    endif ()
    set_property(GLOBAL PROPERTY AISLICER_RUNTIME_LIBS ${_aislicer_runtime})
endif ()
