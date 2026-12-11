cmake_minimum_required(VERSION 3.24)
project(RLMCLauncherNative LANGUAGES CXX)


set(RLMC_ROUTER_BINARY "${CMAKE_CURRENT_SOURCE_DIR}/../rlmc_input_router/bin/Release/RLMCInputRouter.exe")
if(EXISTS "${RLMC_ROUTER_BINARY}")
    get_filename_component(RLMC_ROUTER_BINARY "${RLMC_ROUTER_BINARY}" REALPATH)
    file(SHA256 "${RLMC_ROUTER_BINARY}" ROUTER_SHA256)
    set(ROUTER_RESOURCE_LINE "101 RCDATA \"${RLMC_ROUTER_BINARY}\"\n// Embedded Input Router SHA256: ${ROUTER_SHA256}")
else()
    set(ROUTER_RESOURCE_LINE "")
    message(WARNING "RLMCInputRouter.exe was not built; the native launcher will not contain Input Router until it is built and CMake is reconfigured.")
endif()

# Optional shipping payloads. Downloadable third-party installers are intentionally not embedded.
set(RLMC_BUILD_RESOURCES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/BuildResources")
set(BUILD_RESOURCE_LINES "")
function(append_resource resource_id resource_path output_var)
    if(EXISTS "${resource_path}")
        file(TO_CMAKE_PATH "${resource_path}" normalized_path)
        set(${output_var} "${${output_var}}${resource_id} RCDATA \"${normalized_path}\"\n" PARENT_SCOPE)
        message(STATUS "Embedding RLMC build resource: ${resource_path}")
    endif()
endfunction()
append_resource(201 "${RLMC_BUILD_RESOURCES_DIR}/RLMCOverlayAddon.addon64" BUILD_RESOURCE_LINES)
append_resource(202 "${RLMC_BUILD_RESOURCES_DIR}/RLMCViewProbe.dll" BUILD_RESOURCE_LINES)
append_resource(203 "${RLMC_BUILD_RESOURCES_DIR}/CameraControl.dll" BUILD_RESOURCE_LINES)
append_resource(206 "${RLMC_BUILD_RESOURCES_DIR}/RL-MC-Bridge.zip" BUILD_RESOURCE_LINES)
file(GLOB RLMC_JARS CONFIGURE_DEPENDS "${RLMC_BUILD_RESOURCES_DIR}/rlmc-bridge-capture-*.jar")
if(RLMC_JARS)
    list(GET RLMC_JARS 0 RLMC_JAR)
    append_resource(207 "${RLMC_JAR}" BUILD_RESOURCE_LINES)
endif()
append_resource(208 "${RLMC_BUILD_RESOURCES_DIR}/RLMCworld.zip" BUILD_RESOURCE_LINES)
append_resource(209 "${CMAKE_CURRENT_SOURCE_DIR}/../reshade-overlay/RLMC_Overlay.fx" BUILD_RESOURCE_LINES)

configure_file(assets/launcher.rc.in ${CMAKE_CURRENT_BINARY_DIR}/launcher.rc @ONLY)

add_executable(RLMCLauncher WIN32
    src/main.cpp
    src/localization_catalog.h
    ${CMAKE_CURRENT_BINARY_DIR}/launcher.rc
)
target_compile_features(RLMCLauncher PRIVATE cxx_std_20)
target_compile_definitions(RLMCLauncher PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX D2D1_USE_CMAKE _WIN32_WINNT=0x0A00)
if(MSVC)
    target_compile_options(RLMCLauncher PRIVATE /W4 /O2 /GL /Gy /Gw /permissive- /Zc:__cplusplus /utf-8)
    target_link_options(RLMCLauncher PRIVATE /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /MANIFEST:EMBED "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/assets/launcher.manifest")
    set_property(TARGET RLMCLauncher PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
target_link_libraries(RLMCLauncher PRIVATE d2d1 dwrite user32 gdi32 ws2_32 comdlg32 shell32 ole32 dwmapi)
set_target_properties(RLMCLauncher PROPERTIES OUTPUT_NAME "RLMCLauncher" WIN32_EXECUTABLE TRUE)
add_custom_command(TARGET RLMCLauncher POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/BalanceDefaults.ini"
        "$<TARGET_FILE_DIR:RLMCLauncher>/BalanceDefaults.ini"
    COMMENT "Copying editable RLMC balance defaults next to launcher")
