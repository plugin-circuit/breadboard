cmake_minimum_required(VERSION 3.28)

set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "")
project(breadboard VERSION 0.1.0 LANGUAGES C CXX)
if (APPLE)
	enable_language(OBJC OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# Windows: one static runtime in each binary, as clap-wrapper's own targets have it
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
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

# --- the page and the Faust compiler: files next to each binary (src/Platform.h), not linked in ------------------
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

if (MSVC)
	add_compile_options(/utf-8 /bigobj)
endif()

# --- the CLAP plugin (static; clap-wrapper makes every format of it) --------------------------------------------
add_library(breadboard-impl STATIC
	src/AgentServer.cpp
	src/Factory.cpp
	src/Listen.cpp
	src/Page.cpp
	src/Patch.cpp
	src/Platform.cpp
	src/Plugin.cpp
	src/Preview.cpp
	src/State.cpp
	src/Workbench.cpp)
target_link_libraries(breadboard-impl PUBLIC plugincircuit-core clap)
if (APPLE)
	target_sources(breadboard-impl PRIVATE src/Editor_mac.mm src/PageWindow_mac.mm src/Upload_mac.mm)
	target_link_libraries(breadboard-impl PUBLIC "-framework Cocoa" "-framework WebKit")
	set_source_files_properties(src/Editor_mac.mm src/PageWindow_mac.mm src/Upload_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif (WIN32)
	target_sources(breadboard-impl PRIVATE src/Editor_win.cpp src/PageWindow_win.cpp src/Upload_threaded.cpp)
	target_link_libraries(breadboard-impl PUBLIC winhttp ws2_32 gdiplus comdlg32 shell32 ole32 user32 gdi32)
else()
	find_package(PkgConfig REQUIRED)
	find_package(CURL REQUIRED)
	pkg_check_modules(BREADBOARD_GTK REQUIRED IMPORTED_TARGET gtk+-3.0 webkit2gtk-4.1 x11)
	target_sources(breadboard-impl PRIVATE src/Editor_linux.cpp src/PageWindow_linux.cpp src/Upload_threaded.cpp)
	target_link_libraries(breadboard-impl PUBLIC PkgConfig::BREADBOARD_GTK CURL::libcurl ${CMAKE_DL_LIBS})
endif()
if (MSVC)
	target_compile_options(breadboard-impl PRIVATE /W3)
else()
	target_compile_options(breadboard-impl PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
target_include_directories(breadboard-impl PRIVATE src ${clap-wrapper_SOURCE_DIR}/include)
target_compile_definitions(breadboard-impl PRIVATE BREADBOARD_VERSION="${PROJECT_VERSION}")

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

if (WIN32) # clap-wrapper's Windows standalone uses C++/WinRT
	target_link_libraries(Breadboard_standalone PRIVATE runtimeobject)
endif()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux") # an ID of its own; clap-wrapper gives all its apps the same one (see the plugin repo)
	target_compile_definitions(Breadboard_standalone-clap-wrapper-standalone-lib PRIVATE STANDALONE_APP_ID="studio.plugincircuit.breadboard")
	target_compile_options(Breadboard_standalone-clap-wrapper-standalone-lib PRIVATE "SHELL:-include ${BREADBOARD_PLUGIN_SOURCE_DIR}/cmake/standalone_app_id.h")
endif()
# clap-wrapper lists the plugins for the AUv2 once, when this helper is built: again when the list changes
if (APPLE)
	set_property(TARGET Breadboard_auv2-build-helper APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Factory.cpp)
endif()

# --- breadboard-mcp: what AI agents launch (MCP over stdio); it talks to the open Breadboard windows ------------
add_executable(breadboard-mcp mcp/main.cpp src/Platform.cpp ${BREADBOARD_PLUGIN_SOURCE_DIR}/src/core/Paths.cpp)
target_include_directories(breadboard-mcp PRIVATE src ${BREADBOARD_CHOC_DIR} ${BREADBOARD_PLUGIN_SOURCE_DIR}/src)
target_compile_definitions(breadboard-mcp PRIVATE BREADBOARD_VERSION="${PROJECT_VERSION}")
if (WIN32)
	target_link_libraries(breadboard-mcp PRIVATE ws2_32 shell32)
elseif (NOT APPLE)
	target_link_libraries(breadboard-mcp PRIVATE ${CMAKE_DL_LIBS})
endif()
if (NOT MSVC)
	target_compile_options(breadboard-mcp PRIVATE -Wall -Wextra)
endif()

foreach(format clap vst3 auv2 standalone)
	set(target Breadboard_${format})
	if (NOT TARGET ${target})
		continue()
	endif()
	add_dependencies(${target} breadboard-ui breadboard-mcp)
	if (APPLE)
		set(resources $<TARGET_FILE_DIR:${target}>/../Resources/breadboard)
		set(helper $<TARGET_FILE_DIR:${target}>)
	else()
		set(resources $<TARGET_FILE_DIR:${target}>/Breadboard.resources)
		set(helper ${resources})
	endif()
	add_custom_command(TARGET ${target} POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_directory ${UI_DIST} ${resources}
		COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:breadboard-mcp> ${helper}/$<TARGET_FILE_NAME:breadboard-mcp>
		VERBATIM)
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${UI_DIST}/index.html $<TARGET_FILE:breadboard-mcp>)
	if (APPLE) # the linker's signature doesn't cover what was added: DAWs may refuse the bundle
		add_custom_command(TARGET ${target} POST_BUILD
			COMMAND codesign --force --sign - ${helper}/$<TARGET_FILE_NAME:breadboard-mcp>
			COMMAND codesign --force --sign - $<TARGET_FILE_DIR:${target}>/../..
			VERBATIM)
		# configuring again writes CMake's own Info.plist without linking: put ours back and sign that, too
		set(info $<TARGET_FILE_DIR:${target}>/../Info.plist)
		set(restore)
		if (format STREQUAL "auv2") # names the plugins: without it no DAW finds them
			set(restore COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/${target}-build-helper-output/auv2_Info.plist ${info})
		endif()
		add_custom_target(sign-${target} ALL VERBATIM
			${restore}
			COMMAND sh -c "codesign --verify --deep --strict \"$1\" 2>/dev/null || codesign --force --sign - \"$1\"" sign $<TARGET_FILE_DIR:${target}>/../..)
		add_dependencies(sign-${target} ${target})
	endif()
endforeach()

if (APPLE) # cmake --build build --target install-plugins: for the DAWs of this user
	set(user_plugins $ENV{HOME}/Library/Audio/Plug-Ins)
	set(install_commands)
	foreach(entry clap:CLAP vst3:VST3 component:Components)
		string(REPLACE ":" ";" entry ${entry})
		list(GET entry 0 suffix)
		list(GET entry 1 folder)
		list(APPEND install_commands
			COMMAND ${CMAKE_COMMAND} -E rm -rf ${user_plugins}/${folder}/Breadboard.${suffix}
			COMMAND ditto ${CMAKE_BINARY_DIR}/plugins/Breadboard.${suffix} ${user_plugins}/${folder}/Breadboard.${suffix})
	endforeach()
	add_custom_target(install-plugins ${install_commands} VERBATIM)
	add_dependencies(install-plugins sign-Breadboard_clap sign-Breadboard_vst3 sign-Breadboard_auv2)
endif()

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

if (APPLE)
	set(BREADBOARD_CLAP ${CMAKE_BINARY_DIR}/plugins/Breadboard.clap) # a bundle
else()
	set(BREADBOARD_CLAP $<TARGET_FILE:Breadboard_clap>)
endif()
add_executable(breadboard-host-test tests/host_test.cpp src/State.cpp)
target_include_directories(breadboard-host-test PRIVATE src)
target_link_libraries(breadboard-host-test PRIVATE plugincircuit-core clap)
add_dependencies(breadboard-host-test Breadboard_clap breadboard-fixtures)
add_test(NAME host COMMAND breadboard-host-test ${BREADBOARD_CLAP} ${FIXTURES})
set_tests_properties(host PROPERTIES TIMEOUT 60 LABELS breadboard)

if (APPLE)
	add_executable(breadboard-au-test tests/au_test.cpp)
	target_link_libraries(breadboard-au-test PRIVATE "-framework AudioToolbox" "-framework CoreFoundation")
	add_dependencies(breadboard-au-test sign-Breadboard_auv2)
	add_test(NAME au COMMAND breadboard-au-test ${CMAKE_BINARY_DIR}/plugins/Breadboard.component Breadboard 0 1 2)
	set_tests_properties(au PROPERTIES TIMEOUT 60 LABELS breadboard)
	foreach(suffix clap vst3 component app)
		add_test(NAME signature-${suffix} COMMAND codesign --verify --deep --strict ${CMAKE_BINARY_DIR}/plugins/Breadboard.${suffix})
		set_tests_properties(signature-${suffix} PROPERTIES LABELS breadboard)
	endforeach()
endif()

# runs the page in a window: never shown on macOS, needs a logged-in GUI session; on Linux run it under xvfb-run
if (APPLE)
	add_executable(breadboard-editor-test tests/editor_test.cpp tests/TestWindow_mac.mm)
	target_link_libraries(breadboard-editor-test PRIVATE "-framework Cocoa" "-framework WebKit")
	set_source_files_properties(tests/TestWindow_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
elseif (WIN32)
	add_executable(breadboard-editor-test tests/editor_test.cpp tests/TestWindow_win.cpp)
	target_include_directories(breadboard-editor-test PRIVATE ${BREADBOARD_CHOC_DIR})
else()
	add_executable(breadboard-editor-test tests/editor_test.cpp tests/TestWindow_linux.cpp)
	target_link_libraries(breadboard-editor-test PRIVATE PkgConfig::BREADBOARD_GTK ${CMAKE_DL_LIBS})
endif()
target_link_libraries(breadboard-editor-test PRIVATE clap)
add_dependencies(breadboard-editor-test Breadboard_clap)
set(WINDOW_TEST_ENVIRONMENT "BREADBOARD_TEST_BUN=${BUN_EXECUTABLE};BREADBOARD_TEST_DEVTOOLS=${CMAKE_CURRENT_SOURCE_DIR}/tests/devtools.ts")
foreach(kind synth fx midi app)
	add_test(NAME editor-${kind}
		COMMAND breadboard-editor-test ${BREADBOARD_CLAP} ${kind} ${CMAKE_BINARY_DIR}/editor-${kind}.png
			${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/upload-server.ts)
	set_tests_properties(editor-${kind} PROPERTIES TIMEOUT 60 LABELS "breadboard;gui" ENVIRONMENT "${WINDOW_TEST_ENVIRONMENT}")
endforeach()
if (WIN32) # changes the display's scale: nothing else may run meanwhile
	add_executable(breadboard-scale-test tests/scale_test_win.cpp tests/TestWindow_win.cpp)
	target_include_directories(breadboard-scale-test PRIVATE ${BREADBOARD_CHOC_DIR} ${BREADBOARD_PLUGIN_SOURCE_DIR}/tests)
	target_link_libraries(breadboard-scale-test PRIVATE clap)
	add_dependencies(breadboard-scale-test Breadboard_clap)
	add_test(NAME scale COMMAND breadboard-scale-test ${BREADBOARD_CLAP} ${CMAKE_BINARY_DIR}/scale-150.png)
	set_tests_properties(scale PROPERTIES TIMEOUT 90 LABELS "breadboard;gui" RUN_SERIAL TRUE ENVIRONMENT "${WINDOW_TEST_ENVIRONMENT}")
endif()
# an agent's view: breadboard-mcp, launched as an agent does, against an open window
add_test(NAME mcp COMMAND breadboard-editor-test ${BREADBOARD_CLAP} mcp
	${BUN_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/mcp.test.ts)
set_tests_properties(mcp PROPERTIES TIMEOUT 60 LABELS "breadboard;gui" RUN_SERIAL TRUE ENVIRONMENT "${WINDOW_TEST_ENVIRONMENT}")
