cmake_minimum_required(VERSION 3.28)

set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "")
project(breadboard VERSION 0.1.0 LANGUAGES C CXX)
if (NOT CMAKE_SYSTEM_NAME STREQUAL "Darwin")
	message(FATAL_ERROR "The prototype's editor exists for macOS only")
endif()
enable_language(OBJC OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if (NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(FetchContent)

# --- clap-wrapper (VST3 / AUv2 / standalone around our CLAP): the version the plugin repo pins -------------------
set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES TRUE)
set(CLAP_WRAPPER_DONT_ADD_TARGETS TRUE)
FetchContent_Declare(clap-wrapper
	GIT_REPOSITORY https://github.com/free-audio/clap-wrapper
	GIT_TAG v0.12.1
	GIT_SHALLOW ON)
FetchContent_MakeAvailable(clap-wrapper)

# --- plugincircuit-core from the plugin repo: wclap-bridge (Wasmtime) and the inner CLAP host --------------------
set(BREADBOARD_PLUGIN_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../plugin CACHE PATH "Checkout of the plugin repo")
if (NOT EXISTS ${BREADBOARD_PLUGIN_SOURCE_DIR}/src/core/InnerHost.h)
	message(FATAL_ERROR "No plugin repo at ${BREADBOARD_PLUGIN_SOURCE_DIR}: set BREADBOARD_PLUGIN_SOURCE_DIR")
endif()
set(PLUGINCIRCUIT_BUILD_PLUGIN OFF CACHE BOOL "" FORCE)
add_subdirectory(${BREADBOARD_PLUGIN_SOURCE_DIR} plugincircuit EXCLUDE_FROM_ALL)
FetchContent_GetProperties(wclap-bridge SOURCE_DIR BREADBOARD_BRIDGE_DIR)
set(BREADBOARD_CHOC_DIR ${BREADBOARD_BRIDGE_DIR}/modules/choc)

# --- the page and the Faust compiler: files in each bundle's Resources, not linked in ---------------------------
# Faust (LGPL-2.1) stays separate and replaceable: see README.md.
find_program(BUN_EXECUTABLE bun REQUIRED)
set(UI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ui)
set(UI_DIST ${CMAKE_CURRENT_BINARY_DIR}/ui)
file(GLOB_RECURSE UI_SOURCES CONFIGURE_DEPENDS ${UI_DIR}/src/* ${UI_DIR}/examples/*)
add_custom_command(OUTPUT ${UI_DIST}/index.html
	COMMAND ${BUN_EXECUTABLE} install --frozen-lockfile
	COMMAND ${BUN_EXECUTABLE} build.ts ${UI_DIST}
	WORKING_DIRECTORY ${UI_DIR}
	DEPENDS ${UI_SOURCES} ${UI_DIR}/build.ts ${UI_DIR}/package.json ${UI_DIR}/bun.lock
	COMMENT "Building the page"
	VERBATIM)
add_custom_target(breadboard-ui DEPENDS ${UI_DIST}/index.html)

# --- the CLAP plugin (static; clap-wrapper makes every format of it) --------------------------------------------
add_library(breadboard-impl STATIC
	src/AgentServer.cpp
	src/Factory.cpp
	src/Listen.cpp
	src/Patch.cpp
	src/Plugin.cpp
	src/Preview.cpp
	src/State.cpp
	src/Editor_mac.mm
	src/Upload_mac.mm)
target_link_libraries(breadboard-impl PUBLIC plugincircuit-core clap
	"-framework Cocoa" "-framework WebKit")
target_include_directories(breadboard-impl PRIVATE src ${clap-wrapper_SOURCE_DIR}/include)
target_compile_definitions(breadboard-impl PRIVATE BREADBOARD_VERSION="${PROJECT_VERSION}")
target_compile_options(breadboard-impl PRIVATE -Wall -Wextra -Wno-unused-parameter)
set_source_files_properties(src/Editor_mac.mm src/Upload_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

# clap-wrapper v0.12.1 reads a misspelled C1ST_BUNDLE_IDENTIFER for the VST3 and AUv2 (see the plugin repo)
set(C1ST_BUNDLE_IDENTIFER "studio.plugincircuit.breadboard")
make_clapfirst_plugins(
	TARGET_NAME Breadboard
	IMPL_TARGET breadboard-impl
	OUTPUT_NAME "Breadboard"
	ENTRY_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/Entry.cpp
	BUNDLE_IDENTIFIER "studio.plugincircuit.breadboard"
	BUNDLE_VERSION "${PROJECT_VERSION}"
	PLUGIN_FORMATS CLAP VST3 AUV2
	COPY_AFTER_BUILD FALSE
	ASSET_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins
	STANDALONE_CONFIGURATIONS
		standalone "Breadboard" "studio.plugincircuit.breadboard.synth") # one app for all kinds: Plugin.h, `app_`

# clap-wrapper lists the plugins for the AUv2 once, when this helper is built: again when the list changes
set_property(TARGET Breadboard_auv2-build-helper APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Factory.cpp)

# --- breadboard-mcp: what AI agents launch (MCP over stdio); it talks to the open Breadboard windows ------------
add_executable(breadboard-mcp mcp/main.cpp)
target_include_directories(breadboard-mcp PRIVATE src ${BREADBOARD_CHOC_DIR})
target_compile_definitions(breadboard-mcp PRIVATE BREADBOARD_VERSION="${PROJECT_VERSION}")
target_compile_options(breadboard-mcp PRIVATE -Wall -Wextra)

foreach(target Breadboard_clap Breadboard_vst3 Breadboard_auv2 Breadboard_standalone)
	add_dependencies(${target} breadboard-ui breadboard-mcp)
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory ${UI_DIST} $<TARGET_FILE_DIR:${target}>/../Resources/breadboard
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:breadboard-mcp> $<TARGET_FILE_DIR:${target}>/breadboard-mcp
		VERBATIM)
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${UI_DIST}/index.html $<TARGET_FILE:breadboard-mcp>)
endforeach()

# --- tests -------------------------------------------------------------------------------------------------------
enable_testing()
set(FIXTURES ${CMAKE_BINARY_DIR}/fixtures)
file(GLOB FIXTURE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/patches/*.dsp ${UI_DIR}/examples/*.dsp)
add_custom_command(OUTPUT ${FIXTURES}/stamp
	COMMAND ${BUN_EXECUTABLE} compile-cli.ts ${FIXTURES} ${FIXTURE_SOURCES}
	COMMAND ${CMAKE_COMMAND} -E touch ${FIXTURES}/stamp
	WORKING_DIRECTORY ${UI_DIR}
	DEPENDS ${FIXTURE_SOURCES} ${UI_DIR}/compile-cli.ts ${UI_DIR}/src/compile.ts ${UI_DIST}/index.html
	COMMENT "Compiling the test patches"
	VERBATIM)
add_custom_target(breadboard-fixtures ALL DEPENDS ${FIXTURES}/stamp)

add_executable(breadboard-host-test tests/host_test.cpp src/State.cpp)
target_include_directories(breadboard-host-test PRIVATE src)
target_link_libraries(breadboard-host-test PRIVATE plugincircuit-core clap)
add_dependencies(breadboard-host-test Breadboard_clap breadboard-fixtures)
add_test(NAME host COMMAND breadboard-host-test ${CMAKE_BINARY_DIR}/plugins/Breadboard.clap ${FIXTURES})
set_tests_properties(host PROPERTIES TIMEOUT 60 LABELS breadboard)

# runs the page in a window that is never shown: needs a logged-in GUI session
add_executable(breadboard-editor-test tests/editor_test.mm)
target_link_libraries(breadboard-editor-test PRIVATE clap "-framework Cocoa" "-framework WebKit")
set_source_files_properties(tests/editor_test.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
add_dependencies(breadboard-editor-test Breadboard_clap)
foreach(kind synth fx midi app)
	add_test(NAME editor-${kind}
		COMMAND breadboard-editor-test ${CMAKE_BINARY_DIR}/plugins/Breadboard.clap ${kind} ${CMAKE_BINARY_DIR}/editor-${kind}.png
			${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/upload-server.ts)
	set_tests_properties(editor-${kind} PROPERTIES TIMEOUT 60 LABELS "breadboard;gui")
endforeach()
# an agent's view: breadboard-mcp, launched as an agent does, against an open window
add_test(NAME mcp COMMAND breadboard-editor-test ${CMAKE_BINARY_DIR}/plugins/Breadboard.clap mcp
	${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp.test.ts)
set_tests_properties(mcp PROPERTIES TIMEOUT 60 LABELS "breadboard;gui" RUN_SERIAL TRUE)
