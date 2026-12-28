cmake_minimum_required(VERSION 3.22)

option(MV_UNITY_BUILD "Combine target source files into batches for faster compilation" OFF)

set(PROJECT "HistoryPlugin")
project(${PROJECT}
    DESCRIPTION "In-memory exploration history for ManiVault"
    VERSION 0.1
    LANGUAGES CXX
)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)

set(HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT OFF)
if(TARGET MV_Application)
    set(HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT ON)
endif()
option(HISTORY_PLUGIN_AUTO_INSTALL "Install the plugin after building" ${HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT})

# Network and WebEngineWidgets are included by the public ManiVault headers.
find_package(Qt6 COMPONENTS Widgets Network WebEngineWidgets REQUIRED)

# DevBundle defines the Core target before processing external plugins.
# Only a standalone build needs to locate an installed ManiVault SDK.
if(NOT TARGET ManiVault::Core)
    find_package(ManiVault COMPONENTS Core CONFIG REQUIRED)
endif()

set(PLUGIN
    src/HistoryPlugin.h
    src/HistoryPlugin.cpp
    src/Interaction.h
    src/DatasetSelectionTracker.h
    src/SessionRecorder.h
    src/SessionRecorder.cpp
)
set(MODELS
    src/HistoryModel.h
    src/HistoryModel.cpp
)
set(UI
    src/HistoryExport.h
    src/HistoryExport.cpp
    src/HistoryWidget.h
    src/HistoryWidget.cpp
)
set(AUX PluginInfo.json)

source_group(Plugin FILES ${PLUGIN})
source_group(Models FILES ${MODELS})
source_group(UI FILES ${UI})
source_group(Aux FILES ${AUX})

add_library(${PROJECT} SHARED ${PLUGIN} ${MODELS} ${UI} ${AUX})
target_compile_features(${PROJECT} PRIVATE cxx_std_20)
target_include_directories(${PROJECT} SYSTEM PRIVATE "${ManiVault_INCLUDE_DIR}")
target_link_libraries(${PROJECT} PRIVATE Qt6::Widgets Qt6::Network Qt6::WebEngineWidgets ManiVault::Core)
set_target_properties(${PROJECT} PROPERTIES UNITY_BUILD ${MV_UNITY_BUILD})

if(MSVC)
    target_compile_options(${PROJECT} PRIVATE /EHsc /permissive- /Zc:__cplusplus /utf-8 /W4)
    target_compile_definitions(${PROJECT} PRIVATE NOMINMAX)
    set_property(TARGET ${PROJECT} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${ManiVault_INSTALL_DIR}/$<CONFIG>")
    set_property(TARGET ${PROJECT} PROPERTY VS_DEBUGGER_COMMAND "${ManiVault_INSTALL_DIR}/$<CONFIG>/ManiVault Studio.exe")
endif()

install(TARGETS ${PROJECT}
    RUNTIME DESTINATION Plugins COMPONENT PLUGINS
    LIBRARY DESTINATION Plugins COMPONENT PLUGINS
)

if(HISTORY_PLUGIN_AUTO_INSTALL)
    add_custom_command(TARGET ${PROJECT} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_CURRENT_BINARY_DIR}"
            --config $<CONFIG> --component PLUGINS --prefix "${ManiVault_INSTALL_DIR}/$<CONFIG>"
        VERBATIM
    )
endif()

mv_handle_plugin_config(${PROJECT})
