cmake_minimum_required(VERSION 3.22)

option(MV_UNITY_BUILD "Combine target source files into batches for faster compilation" OFF)

# -----------------------------------------------------------------------------
# History Plugin
# -----------------------------------------------------------------------------
set(PROJECT "HistoryPlugin")

PROJECT(${PROJECT}
        DESCRIPTION "In-memory exploration history for ManiVault"
        VERSION 0.1
        LANGUAGES CXX
)

# -----------------------------------------------------------------------------
# CMake Options
# -----------------------------------------------------------------------------
set(CMAKE_INCLUDE_CURRENT_DIR ON)

set(HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT OFF)
if(TARGET MV_Application)
    set(HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT ON)
endif()

option(HISTORY_PLUGIN_AUTO_INSTALL "Install the plugin after building" ${HISTORY_PLUGIN_AUTO_INSTALL_DEFAULT})

# -----------------------------------------------------------------------------
# Dependencies
# -----------------------------------------------------------------------------
find_package(Qt6 COMPONENTS Widgets Network WebEngineWidgets REQUIRED)

if(NOT TARGET ManiVault::Core)
    find_package(ManiVault COMPONENTS Core ClusterData CONFIG REQUIRED)
endif()

# -----------------------------------------------------------------------------
# Source files
# -----------------------------------------------------------------------------
set(PLUGIN
    src/HistoryPlugin.h
    src/HistoryPlugin.cpp
)

set(UI
    src/HistoryWidget.h
    src/HistoryWidget.cpp
    src/HistoryExport.h
    src/HistoryExport.cpp
)

set(Models
    src/HistoryModel.h
    src/HistoryModel.cpp
)

set(Recording
    src/Interaction.h
    src/ClusterSelection.h
    src/DatasetSelectionTracker.h
    src/SessionRecorder.h
    src/SessionRecorder.cpp
)

set(AUX
    PluginInfo.json
)

set(SOURCES ${PLUGIN} ${UI} ${Models} ${Recording})

source_group(Plugin FILES ${PLUGIN})
source_group(UI FILES ${UI})
source_group(Models FILES ${Models})
source_group(Recording FILES ${Recording})
source_group(Aux FILES ${AUX})

# -----------------------------------------------------------------------------
# CMake Target
# -----------------------------------------------------------------------------
add_library(${PROJECT} SHARED ${SOURCES} ${AUX})

# -----------------------------------------------------------------------------
# Target include directories
# -----------------------------------------------------------------------------
target_include_directories(${PROJECT} SYSTEM PRIVATE "${ManiVault_INCLUDE_DIR}")

# -----------------------------------------------------------------------------
# Target properties
# -----------------------------------------------------------------------------
target_compile_features(${PROJECT} PRIVATE cxx_std_20)

set_target_properties(${PROJECT} PROPERTIES
    AUTOMOC ON
    UNITY_BUILD ${MV_UNITY_BUILD}
)

if(MSVC)
    target_compile_options(${PROJECT} PRIVATE /EHsc /permissive- /Zc:__cplusplus /utf-8 /W4)
    target_compile_definitions(${PROJECT} PRIVATE NOMINMAX)
endif()

# -----------------------------------------------------------------------------
# Target library linking
# -----------------------------------------------------------------------------
target_link_libraries(${PROJECT} PRIVATE Qt6::Widgets)
target_link_libraries(${PROJECT} PRIVATE Qt6::Network)
target_link_libraries(${PROJECT} PRIVATE Qt6::WebEngineWidgets)

target_link_libraries(${PROJECT} PRIVATE ManiVault::Core)
target_link_libraries(${PROJECT} PRIVATE ManiVault::ClusterData)

# -----------------------------------------------------------------------------
# Target installation
# -----------------------------------------------------------------------------
install(TARGETS ${PROJECT}
    RUNTIME DESTINATION Plugins COMPONENT PLUGINS # Windows .dll
    LIBRARY DESTINATION Plugins COMPONENT PLUGINS # Linux/Mac .so
)

if(HISTORY_PLUGIN_AUTO_INSTALL)
    add_custom_command(TARGET ${PROJECT} POST_BUILD
        COMMAND "${CMAKE_COMMAND}"
            --install "${CMAKE_CURRENT_BINARY_DIR}"
            --config $<CONFIGURATION>
            --component PLUGINS
            --prefix "${ManiVault_INSTALL_DIR}/$<CONFIGURATION>"
        VERBATIM
    )
endif()

mv_handle_plugin_config(${PROJECT})

# -----------------------------------------------------------------------------
# Miscellaneous
# -----------------------------------------------------------------------------
if(MSVC)
    set_property(TARGET ${PROJECT} PROPERTY VS_DEBUGGER_WORKING_DIRECTORY "${ManiVault_INSTALL_DIR}/$<CONFIG>")
    set_property(TARGET ${PROJECT} PROPERTY VS_DEBUGGER_COMMAND "${ManiVault_INSTALL_DIR}/$<CONFIG>/ManiVault Studio.exe")
endif()
