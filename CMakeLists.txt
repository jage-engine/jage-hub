cmake_minimum_required(VERSION 4.0)
cmake_policy(VERSION 3.28)

project(JageHub
    DESCRIPTION "JAGE Hub: installs, updates and starts JAGE engines and manages packages and modules"
    LANGUAGES C CXX)

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/HubEngine.cmake")

# The engine pin (docs/development.md "Engine"): one release of the public engine in engine-release, or one commit in engine-commit
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/engine-release")
    set(_hub_pin_file engine-release)
    hub_engine_release("${CMAKE_CURRENT_SOURCE_DIR}/engine-release" _hub_pin_repo JAGE_HUB_ENGINE_COMMIT)
else()
    set(_hub_pin_file engine-commit)
    set(_hub_pin_repo "")
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/engine-commit" JAGE_HUB_ENGINE_COMMIT LIMIT_COUNT 1 REGEX "^[0-9a-f]+$")
endif()
string(LENGTH "${JAGE_HUB_ENGINE_COMMIT}" _hub_pin_length)
if(NOT _hub_pin_length EQUAL 40)
    message(FATAL_ERROR "${_hub_pin_file} must hold one full engine commit sha, got '${JAGE_HUB_ENGINE_COMMIT}'")
endif()

set(JAGE_ENGINE_DIR "" CACHE PATH "Local engine checkout; empty fetches the commit in ${_hub_pin_file}")
set(JAGE_ENGINE_REPOSITORY "" CACHE STRING "Engine repository for the pinned fetch; empty takes the one engine-release names, or the sibling of this checkout's origin")
if(JAGE_ENGINE_DIR STREQUAL "")
    if(JAGE_ENGINE_REPOSITORY STREQUAL "" AND _hub_pin_repo)
        set(_hub_engine_repo "${_hub_pin_repo}")
    elseif(JAGE_ENGINE_REPOSITORY STREQUAL "")
        hub_engine_repository(_hub_engine_repo)
    else()
        set(_hub_engine_repo "${JAGE_ENGINE_REPOSITORY}")
    endif()
    set(_hub_engine_dir "${CMAKE_CURRENT_SOURCE_DIR}/build/_engine/${JAGE_HUB_ENGINE_COMMIT}")
    hub_fetch_engine("${_hub_engine_repo}" "${JAGE_HUB_ENGINE_COMMIT}" "${_hub_engine_dir}")
else()
    file(REAL_PATH "${JAGE_ENGINE_DIR}" _hub_engine_dir)
    if(NOT EXISTS "${_hub_engine_dir}/cmake/JageWarnings.cmake")
        message(FATAL_ERROR "JAGE_ENGINE_DIR=${JAGE_ENGINE_DIR} is not a JAGE engine checkout (no cmake/JageWarnings.cmake)")
    endif()
    hub_engine_head("${_hub_engine_dir}" _hub_engine_head)
    if(NOT _hub_engine_head STREQUAL JAGE_HUB_ENGINE_COMMIT)
        message(WARNING "JAGE_ENGINE_DIR is at engine commit '${_hub_engine_head}', ${_hub_pin_file} pins ${JAGE_HUB_ENGINE_COMMIT}")
    endif()
endif()
message(STATUS "JAGE Hub builds against the engine in ${_hub_engine_dir}")

# The Hub's version from its own tags with the engine's rule and its commit (docs/development.md "Version"); a new commit or tag configures again.
set(JAGE_HUB_VERSION "" CACHE STRING "The Hub's version as SemVer, for a tree whose tags git cannot reach (a shallow checkout); empty: from the Hub's tags")
execute_process(COMMAND "${CMAKE_COMMAND}" "-DJAGE_VERSION_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DJAGE_VERSION=${JAGE_HUB_VERSION}"
    -P "${_hub_engine_dir}/cmake/JageVersion.cmake"
    OUTPUT_VARIABLE _hub_version OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _hub_version_error RESULT_VARIABLE _hub_version_rc)
if(NOT _hub_version_rc EQUAL 0 OR NOT _hub_version MATCHES "^([^+]+)\\+")
    string(REPLACE "-DJAGE_VERSION=" "-DJAGE_HUB_VERSION=" _hub_version_error "${_hub_version_error}")
    message(FATAL_ERROR "JAGE Hub version: ${_hub_version_error}")
endif()
set(JAGE_HUB_VERSION_NAME "${CMAKE_MATCH_1}")
string(REGEX REPLACE "^[^+]+\\+" "" JAGE_HUB_COMMIT "${_hub_version}")
# The development Hub key's seed is published in the engine's source: a Hub compiled with it is a trial, below every real version, so no real setup hands over to it
string(TOLOWER "${JAGE_HUB_PUBLIC_KEY}" _hub_public_key)
if(_hub_public_key MATCHES "44e021cf625cd3c09f433fccfaf72be6c667764486c66c55f1b954eaddbd50ec" AND NOT JAGE_HUB_VERSION_NAME MATCHES "^0\\.0\\.0-trial\\.[1-9][0-9]*$")
    message(FATAL_ERROR "JAGE_HUB_PUBLIC_KEY is the development Hub key, whose seed is published: only a trial build takes it (-DJAGE_HUB_VERSION=0.0.0-trial.<number>, one higher for every setup program)")
endif()
set(JAGE_HUB_DOWNLOAD_PAGE "https://jage.io/download" CACHE STRING "The https address of the page the JAGE Hub's files are downloaded from")
if(NOT JAGE_HUB_DOWNLOAD_PAGE MATCHES "^https://[A-Za-z0-9./_-]+$")
    message(FATAL_ERROR "JAGE_HUB_DOWNLOAD_PAGE is the https address of a page: ${JAGE_HUB_DOWNLOAD_PAGE}")
endif()
# the watch configures again on a new commit or tag; the commit is the version script's, which knows a tree inside another checkout
include("${_hub_engine_dir}/cmake/JageGitWatch.cmake")
jage_git_commit("${CMAKE_CURRENT_SOURCE_DIR}" _hub_git_commit _hub_watched)
# The public source of the open engine every fresh Hub offers (docs/development.md "The public source").
set(JAGE_HUB_PUBLIC_SOURCE "https://github.com/jage-engine" CACHE STRING "The address below which the release pages of the open engine and of the JAGE Hub lie, without a slash at its end; empty: a Hub without a public source")
set(JAGE_HUB_PUBLIC_SOURCE_NAME "jage" CACHE STRING "The name of the public source among the feeds")
if(NOT JAGE_HUB_PUBLIC_SOURCE MATCHES "^(https://[A-Za-z0-9.-]+(:[0-9]+)?(/[A-Za-z0-9._~-]+)*)?$")
    message(FATAL_ERROR "JAGE_HUB_PUBLIC_SOURCE=${JAGE_HUB_PUBLIC_SOURCE} is no https address without a slash at its end")
endif()
if(NOT JAGE_HUB_PUBLIC_SOURCE_NAME MATCHES "^[a-z0-9-]+$")
    message(FATAL_ERROR "JAGE_HUB_PUBLIC_SOURCE_NAME=${JAGE_HUB_PUBLIC_SOURCE_NAME}: a feed's name is lower-case letters, digits and hyphens")
endif()
configure_file(hub/src/hub_build.cpp.in "${CMAKE_CURRENT_BINARY_DIR}/generated/hub_build.cpp" @ONLY)
message(STATUS "JAGE Hub version: ${JAGE_HUB_VERSION_NAME}+${JAGE_HUB_COMMIT}")

# The engine's language settings, repeated because the engine sets them in its own directory scope (engine manual 01, "Modules").
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Deterministic builds: no absolute path of this tree in an object; the engine maps its own tree to jage/.
if(MSVC)
    # the static C runtime for the Hub and the engine targets below it: the folder ships no library, so every program is vendor-signed
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
    # the engine's headers call getenv and fopen with checked sizes, as the engine's own directory allows
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_options(/Brepro)
    # an image names its PDB by file name only, never the folder it was built in
    add_link_options(/Brepro /PDBALTPATH:%_PDB%)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(/clang:-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=.)
    else()
        # cl takes /pathmap only with /experimental:deterministic and matches native backslash paths
        file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" _hub_root_native)
        add_compile_options(/experimental:deterministic /pathmap:${_hub_root_native}=.)
    endif()
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=. -fno-record-command-line)
    add_link_options(-Wl,-S)
endif()
if(APPLE)
    foreach(lang C CXX)
        set(CMAKE_${lang}_ARCHIVE_CREATE "ZERO_AR_DATE=1 <CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_${lang}_ARCHIVE_APPEND "ZERO_AR_DATE=1 <CMAKE_AR> q <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_${lang}_ARCHIVE_FINISH "ZERO_AR_DATE=1 <CMAKE_RANLIB> <TARGET>")
    endforeach()
endif()

enable_testing()

# The Hub runs its own fixtures without configuring the engine's suites.
if((NOT DEFINED JAGE_BUILD_TREE OR JAGE_BUILD_TREE STREQUAL "AUTO") AND NOT CMAKE_CROSSCOMPILING
   AND NOT (JAGE_RELEASE_PUBLIC_KEY OR JAGE_HUB_PUBLIC_KEY OR JAGE_HUB_APPLE_TEAM_ID OR JAGE_EXPORT_PUBLIC_KEY
            OR JAGE_EXPORT_LICENSED_KEY OR JAGE_PACKAGE_PUBLIC_KEY OR JAGE_PACKAGE_LICENSED_KEY))
    set(JAGE_BUILD_TREE ON)
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/HubKeys.cmake")
if(JAGE_HUB_PUBLIC_KEY OR JAGE_HUB_APPLE_TEAM_ID)
    if(JAGE_BUILD_TREE AND NOT JAGE_BUILD_TREE STREQUAL "AUTO")
        message(FATAL_ERROR "JAGE_BUILD_TREE cannot be ON for a Hub with compiled keys or a vendor team")
    endif()
    set(JAGE_BUILD_TREE OFF)
endif()

# The engine as a subproject: only the engine targets the Hub links are built.
add_subdirectory("${_hub_engine_dir}" jage EXCLUDE_FROM_ALL)
if(JAGE_LINUX_PORTABLE)
    # the engine's option for the image of its tools/ci/steam-runtime: the C++ runtime inside each program, as in the engine's own
    add_link_options(-static-libstdc++)
endif()

# The engine's build-profile definitions, directory-scoped there as well.
add_compile_definitions(JAGE_PROFILE_${JAGE_PROFILE}=1 JAGE_PROFILE_NAME="${JAGE_PROFILE}")

find_package(Python3 REQUIRED COMPONENTS Interpreter)

if(WIN32)
    set(HUB_CONSOLE_TWIN 1)
else()
    set(HUB_CONSOLE_TWIN 0)
endif()
set(HUB_BIN "${PROJECT_BINARY_DIR}/bin")
set(HUB_DATA "${PROJECT_BINARY_DIR}/share/jage-hub")

# The tokens of the engine's design system: the :root block of the editor's sheet, which hub.uss builds on.
set(_hub_editor_sheet "${_hub_engine_dir}/engine/editor/theme/editor.uss")
file(READ "${_hub_editor_sheet}" _hub_editor_text)
string(REGEX MATCH ":root[ \t\r\n]*\\{[^}]*\\}" _hub_tokens "${_hub_editor_text}")
if(_hub_tokens STREQUAL "")
    message(FATAL_ERROR "${_hub_editor_sheet} holds no :root token block")
endif()
file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/tokens.uss" CONTENT "${_hub_tokens}\n" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_hub_editor_sheet}")

# The data folder beside bin/: sheets, markup, fonts with their licences, and the compiled canvas set.
set(_hub_data_files
    "${PROJECT_BINARY_DIR}/tokens.uss=tokens.uss"
    "${CMAKE_CURRENT_SOURCE_DIR}/hub/theme/hub.uss=hub.uss"
    "${CMAKE_CURRENT_SOURCE_DIR}/hub/ui/hub.uxml=hub.uxml")
foreach(_font IN ITEMS LICENSE-Roboto.txt Roboto-Regular.ttf OFL-NotoNaskhArabic.txt NotoNaskhArabic-Regular.ttf)
    list(APPEND _hub_data_files "${_hub_engine_dir}/engine/ui/fonts/${_font}=fonts/${_font}")
endforeach()
# the engine's default font library, so every script a project or package name uses has its face
foreach(_font IN LISTS JAGE_FETCHED_FONT_FILES)
    list(APPEND _hub_data_files "${JAGE_FONTS_DIR}/${_font}=fonts/${_font}")
endforeach()
set(_hub_data_outputs)
foreach(_pair IN LISTS _hub_data_files)
    string(REPLACE "=" ";" _pair "${_pair}")
    list(GET _pair 0 _from)
    list(GET _pair 1 _to)
    add_custom_command(OUTPUT "${HUB_DATA}/${_to}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_from}" "${HUB_DATA}/${_to}"
        DEPENDS "${_from}" VERBATIM)
    list(APPEND _hub_data_outputs "${HUB_DATA}/${_to}")
endforeach()
add_custom_target(jage_hub_data ALL DEPENDS ${_hub_data_outputs})

# The program's code, shared by the console program, the Windows window program and the tests.
set(_distribution "${CMAKE_CURRENT_SOURCE_DIR}/hub/distribution")
add_library(hub_distribution OBJECT hub/distribution/hub_package.cpp)
target_include_directories(hub_distribution BEFORE PUBLIC "${_distribution}/include" "${_distribution}")
target_link_libraries(hub_distribution PUBLIC jage::packages jage::codesign)
jage_apply_warnings(hub_distribution)

function(hub_distribution_keys target keys team)
    target_sources(${target} PRIVATE hub/distribution/hub_keys.cpp)
    target_include_directories(${target} BEFORE PRIVATE "${_distribution}/include" "${_distribution}")
    target_compile_definitions(${target} PRIVATE "JAGE_HUB_PUBLIC_KEY=\"${keys}\"" "JAGE_HUB_APPLE_TEAM_ID=\"${team}\"")
endfunction()

# The feed operator's tool stays outside the install component.
add_executable(hub_package_tool hub/distribution/hub_cli.cpp)
set_target_properties(hub_package_tool PROPERTIES OUTPUT_NAME jage-hub-package RUNTIME_OUTPUT_DIRECTORY "${HUB_BIN}")
target_link_libraries(hub_package_tool PRIVATE hub_distribution)
hub_distribution_keys(hub_package_tool "${_jage_hub_key_list}" "${JAGE_HUB_APPLE_TEAM_ID}")
jage_apply_warnings(hub_package_tool)

# The engine's processor check before any other code, as in its own programs: on a processor without x86-64-v3 a program says so and ends.
function(hub_processor_check target)
    if(JAGE_CPU_FLOOR)
        target_link_libraries(${target} PRIVATE jage_cpu_floor_exe)
    endif()
endfunction()

add_executable(hub_current hub/distribution/launcher.cpp)
# in a folder of its own: use_hub places a launcher found beside the running program, and beside the tests there is none
set_target_properties(hub_current PROPERTIES OUTPUT_NAME jage-hub-launcher RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/launcher")
target_include_directories(hub_current PRIVATE "${_distribution}/include" "${_distribution}")
target_link_libraries(hub_current PRIVATE jage::core)
hub_processor_check(hub_current)
if(WIN32)
    set_target_properties(hub_current PROPERTIES WIN32_EXECUTABLE ON)
    target_link_options(hub_current PRIVATE /ENTRY:mainCRTStartup)
    target_link_libraries(hub_current PRIVATE user32)
    target_sources(hub_current PRIVATE "${_hub_engine_dir}/engine/platform/icon/jage.rc")
    set_source_files_properties("${_hub_engine_dir}/engine/platform/icon/jage.rc" PROPERTIES
        OBJECT_DEPENDS "${_hub_engine_dir}/engine/platform/icon/jage.ico" COMPILE_OPTIONS "/I${_hub_engine_dir}/engine/platform/icon")
    if(JAGE_SANITIZER STREQUAL "")
        target_link_options(hub_current PRIVATE /DEPENDENTLOADFLAG:0x800)
    endif()
endif()
jage_apply_warnings(hub_current)

set(_hub_sources
    hub/src/state.cpp
    hub/src/settings.cpp
    hub/src/pages/pages.cpp
    hub/src/app/instance.cpp
    hub/src/commands/run.cpp
    hub/src/commands/hub_side.cpp
    hub/src/commands/open_command.cpp
    hub/src/commands/project_command.cpp
    hub/src/commands/manual_command.cpp
    hub/src/commands/engine_command.cpp
    hub/src/commands/feed_command.cpp
    hub/src/engines.cpp
    hub/src/public_source.cpp
    hub/src/release_source.cpp
    hub/src/plain_words.cpp
    hub/src/no_models.cpp
    hub/src/commands/package_command.cpp
    hub/src/commands/module_command.cpp
    hub/src/commands/passthrough.cpp
    hub/src/platforms.cpp
    hub/src/project_file.cpp
    hub/src/projects.cpp
    hub/src/new_project.cpp
    hub/src/commands/template_command.cpp
    hub/src/manual.cpp
    hub/src/packages.cpp
    hub/src/identity.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/generated/hub_build.cpp"
    hub/src/engine_client.cpp
    hub/src/contract_v1.cpp
    hub/src/self_update.cpp
    hub/src/code_files.cpp
    hub/src/packaging.cpp
    hub/src/process_end.cpp
    hub/src/process_identity.cpp
    hub/src/first_install.cpp
    hub/src/commands/hub_command.cpp
    hub/src/app/data.cpp hub/src/app/hub_app.cpp hub/src/app/paths.cpp hub/src/app/projects_page.cpp hub/src/app/learn_page.cpp hub/src/app/look.cpp hub/src/app/about_page.cpp hub/src/app/engines_page.cpp hub/src/app/start_card.cpp
    hub/src/app/packages_page.cpp hub/src/app/platforms_page.cpp hub/src/app/update_bar.cpp hub/src/app/new_project_page.cpp hub/src/app/thumbnails.cpp hub/src/app/install_page.cpp)
add_library(jage_hub_objects OBJECT ${_hub_sources})
hub_distribution_keys(jage_hub_objects "${_jage_hub_key_list}" "${JAGE_HUB_APPLE_TEAM_ID}")
target_include_directories(jage_hub_objects BEFORE PUBLIC "${_distribution}/include" "${_distribution}")
target_link_libraries(jage_hub_objects PUBLIC hub_distribution "$<TARGET_OBJECTS:hub_distribution>")
target_include_directories(jage_hub_objects PUBLIC hub/src)
target_compile_definitions(jage_hub_objects PUBLIC JAGE_HUB_CONSOLE_TWIN=${HUB_CONSOLE_TWIN} JAGE_HUB_LAUNCHER_NAME="$<TARGET_FILE_BASE_NAME:jage_launcher>")
# the link set; tools/native_ui_links.json pins what it brings
target_link_libraries(jage_hub_objects PUBLIC jage::ui jage::packages jage::codesign)
set_target_properties(jage_hub_objects PROPERTIES JAGE_SHADER_CACHE_ONLY ON)
jage_apply_warnings(jage_hub_objects)

add_executable(jage_hub hub/src/main.cpp)
target_compile_definitions(jage_hub PRIVATE JAGE_HUB_WINDOW_FACE=0)
target_link_libraries(jage_hub PRIVATE jage_hub_objects)
hub_processor_check(jage_hub)
set_target_properties(jage_hub PROPERTIES OUTPUT_NAME jage-hub RUNTIME_OUTPUT_DIRECTORY "${HUB_BIN}" JAGE_SHADER_CACHE_ONLY ON)
jage_apply_warnings(jage_hub)
add_dependencies(jage_hub jage_hub_data)
jage_precompiled_canvas(jage_hub "${HUB_DATA}/shaders")
set(_hub_programs "--program" "bin/jage-hub${CMAKE_EXECUTABLE_SUFFIX}" "$<TARGET_FILE:jage_hub>")
# the engine's launcher beside the Hub's program: use copies it into <home>/current/bin when the engine to make current has none
add_custom_command(OUTPUT "${HUB_BIN}/jage-launcher${CMAKE_EXECUTABLE_SUFFIX}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:jage_launcher>" "${HUB_BIN}/jage-launcher${CMAKE_EXECUTABLE_SUFFIX}"
    DEPENDS jage_launcher "$<TARGET_FILE:jage_launcher>" VERBATIM)
set(_hub_launchers "${HUB_BIN}/jage-launcher${CMAKE_EXECUTABLE_SUFFIX}")
if(WIN32)
    # the Hub launcher beside it: copied to <home>/hub/current/JAGE Hub.exe, which the system entries name
    add_custom_command(OUTPUT "${HUB_BIN}/jage-hub-launcher.exe"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:hub_current>" "${HUB_BIN}/jage-hub-launcher.exe"
        DEPENDS hub_current "$<TARGET_FILE:hub_current>" VERBATIM)
    list(APPEND _hub_launchers "${HUB_BIN}/jage-hub-launcher.exe")
endif()
add_custom_target(jage_hub_launchers_beside DEPENDS ${_hub_launchers})
add_dependencies(jage_hub jage_hub_launchers_beside)
if(WIN32)
    # the window program a person starts: no console, the same main as the console program
    add_executable(jage_hub_window WIN32 hub/src/main.cpp)
    target_compile_definitions(jage_hub_window PRIVATE JAGE_HUB_WINDOW_FACE=1)
    target_link_libraries(jage_hub_window PRIVATE jage_hub_objects)
    hub_processor_check(jage_hub_window)
    target_link_options(jage_hub_window PRIVATE /ENTRY:mainCRTStartup)
    set_target_properties(jage_hub_window PROPERTIES OUTPUT_NAME "JAGE Hub" RUNTIME_OUTPUT_DIRECTORY "${HUB_BIN}" JAGE_SHADER_CACHE_ONLY ON)
    jage_apply_warnings(jage_hub_window)
    add_dependencies(jage_hub_window jage_hub)
    list(APPEND _hub_programs "--program" "bin/JAGE Hub.exe" "$<TARGET_FILE:jage_hub_window>")
endif()

# The bundle, the Windows resources and the install folder of each system (docs/development.md "Packaging").
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/HubPackage.cmake")

# The stand-in engine of the contract tests: answers as an engine's jage from a recording of tools/record_contract.py.
add_executable(jage_standin_engine tests/standin/standin_engine.cpp)
target_link_libraries(jage_standin_engine PRIVATE jage::platform)
target_include_directories(jage_standin_engine PRIVATE "${_distribution}")
jage_apply_warnings(jage_standin_engine)

# The stand-in of a new JAGE Hub that fails its start: it ends at once or stays silent, as its .cfg beside it says.
add_executable(jage_standin_new_hub tests/standin/standin_new_hub.cpp)
target_link_libraries(jage_standin_new_hub PRIVATE jage::platform)
jage_apply_warnings(jage_standin_new_hub)

foreach(_fixture IN ITEMS hub_fixture_dev hub_fixture_shipped hub_fixture_keyed)
    add_executable(${_fixture} tests/standin/standin_hub.cpp)
    target_link_libraries(${_fixture} PRIVATE hub_distribution)
    if(NOT _fixture STREQUAL "hub_fixture_dev")
        set_target_properties(${_fixture} PROPERTIES JAGE_NO_BUILD_TREE ON)
    endif()
    if(_fixture STREQUAL "hub_fixture_keyed")
        hub_distribution_keys(${_fixture} "17cb79fb2b4120f2b1ec65e4198d6e08b28e813feb01e4a400839b85e18080ce" "ABCDE12345")
    else()
        hub_distribution_keys(${_fixture} "" "")
    endif()
    jage_apply_warnings(${_fixture})
endforeach()

add_executable(jage_hub_tests tests/main.cpp tests/test_hub_package.cpp tests/test_commands.cpp tests/test_settings.cpp tests/test_requests.cpp
    tests/standin.cpp tests/test_engine_client.cpp tests/test_contract.cpp tests/test_projects.cpp tests/test_packages.cpp tests/test_platforms.cpp tests/test_self_update.cpp
    tests/test_packaging.cpp tests/test_first_install.cpp tests/test_public_source.cpp tests/hub_fixture.cpp tests/file_server.cpp tests/test_window.cpp)
target_link_libraries(jage_hub_tests PRIVATE jage_hub_objects jage::test)
target_compile_definitions(jage_hub_tests PRIVATE HUB_PROGRAM="$<TARGET_FILE:jage_hub>" LAUNCHER_PROGRAM="$<TARGET_FILE:jage_launcher>" HUB_DATA_DIR="${HUB_DATA}" NEW_HUB_STANDIN="$<TARGET_FILE:jage_standin_new_hub>"
    HUB_REFS="${CMAKE_CURRENT_SOURCE_DIR}/tests/ref" STANDIN_PROGRAM="$<TARGET_FILE:jage_standin_engine>"
    HUB_RECORDED="${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/recorded" HUB_TLS_FIXTURES="${_hub_engine_dir}/engine/assets/tests/fixtures/tls"
    HUB_ENGINE_TEMPLATES="${_hub_engine_dir}/templates")
target_include_directories(jage_hub_tests PRIVATE tests)
target_compile_definitions(jage_hub_tests PRIVATE
    "JAGE_STANDIN_HUB=\"$<TARGET_FILE:hub_fixture_dev>\""
    "JAGE_STANDIN_HUB_SHIPPED=\"$<TARGET_FILE:hub_fixture_shipped>\""
    "JAGE_STANDIN_HUB_KEYED=\"$<TARGET_FILE:hub_fixture_keyed>\""
    "JAGE_HUB_LAUNCHER=\"$<TARGET_FILE:hub_current>\"")
add_dependencies(jage_hub_tests hub_current hub_fixture_dev hub_fixture_shipped hub_fixture_keyed hub_package_tool)
add_test(NAME hub.distribution_cli COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tests/distribution_cli.py"
    "$<TARGET_FILE:hub_package_tool>" "$<TARGET_FILE:hub_fixture_dev>" "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/hub" "$<TARGET_FILE:hub_fixture_shipped>")
if(WIN32)
    target_compile_definitions(jage_hub_tests PRIVATE HUB_WINDOW_PROGRAM="$<TARGET_FILE:jage_hub_window>")
    add_dependencies(jage_hub_tests jage_hub_window)
else()
    target_compile_definitions(jage_hub_tests PRIVATE HUB_WINDOW_PROGRAM="")
endif()
set_target_properties(jage_hub_tests PROPERTIES JAGE_SHADER_CACHE_ONLY ON)
jage_apply_warnings(jage_hub_tests)
add_dependencies(jage_hub_tests jage_hub jage_standin_engine jage_standin_new_hub)

# The suites (docs/development.md "Tests"): one ctest each, all labelled hub.
option(JAGE_HUB_GRAPHICS_TESTS "Run the tests that draw a window; OFF on a machine without a graphics device the engine takes" ON)
set(_hub_suites hub_package commands settings requests engine_client contract_recorded contract_older contract_newer projects packages platforms self_update packaging first_install public_source)
if(JAGE_HUB_GRAPHICS_TESTS)
    list(APPEND _hub_suites window instance self_update_window)
    set(_hub_package_graphics "")
else()
    set(_hub_package_graphics --without-graphics)
endif()
foreach(_suite IN LISTS _hub_suites)
    add_test(NAME hub.${_suite} COMMAND jage_hub_tests ${_suite})
endforeach()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # the program's own window on an X server and a window manager of the test's own (README "Tests")
    foreach(_suite commands instance)
        add_test(NAME hub.x11_${_suite} COMMAND "${Python3_EXECUTABLE}" -X utf8 "${_hub_engine_dir}/tools/ci/virtual_display.py" --wm openbox -- "$<TARGET_FILE:jage_hub_tests>" ${_suite})
        set_tests_properties(hub.x11_${_suite} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
endif()
if(APPLE)
    set(_hub_system macos)
elseif(WIN32)
    set(_hub_system windows)
else()
    set(_hub_system linux)
endif()
add_test(NAME hub.native_ui COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_native_ui.py"
    --ninja "${PROJECT_BINARY_DIR}/build.ninja" --system ${_hub_system} --data "${HUB_DATA}" ${_hub_programs})
# a source behind https, read from a server of the test
if(NOT WIN32)
    add_test(NAME hub.https_source COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tests/https_source.py" "$<TARGET_FILE:jage_hub>")
endif()
# the release run's lists and packages, read over https from a server that answers as GitHub does
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME hub.release_source COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tests/release_source_test.py" "$<TARGET_FILE:jage_hub>"
        "${CMAKE_CURRENT_SOURCE_DIR}" "${PROJECT_BINARY_DIR}" "${CMAKE_COMMAND}")
endif()
# the install folder, the unsigned form packed twice, the manifest, the dry-run signature and the four-key rule (docs/development.md "Packaging")
add_test(NAME hub.package COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tests/package_test.py"
    --build "${PROJECT_BINARY_DIR}" --source "${CMAKE_CURRENT_SOURCE_DIR}" --cmake "${CMAKE_COMMAND}" --engine "${_hub_engine_dir}" ${_hub_package_graphics})
# the engine's gates from the pin, run on this tree (engine manual 01, "Gates on another tree")
add_test(NAME hub.design_lint COMMAND "${Python3_EXECUTABLE}" "${_hub_engine_dir}/tools/gates/design_lint.py"
    --root "${CMAKE_CURRENT_SOURCE_DIR}" hub/theme/hub.uss "${PROJECT_BINARY_DIR}/tokens.uss")
set(_hub_gate ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_gate.py" --engine "${_hub_engine_dir}" --root "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME hub.style_lint COMMAND ${_hub_gate} -- "${_hub_engine_dir}/tools/gates/style_lint.py" --root {root} {paths})
add_test(NAME hub.console_terms COMMAND ${_hub_gate} -- "${_hub_engine_dir}/tools/gates/console_terms.py" --root {root} {paths})
add_test(NAME hub.references COMMAND ${_hub_gate} --mirror -- "${_hub_engine_dir}/tools/ci/check_references.py"
    --groups "${CMAKE_CURRENT_SOURCE_DIR}/tools/reference_groups.json" {root})
# the binary files' licences; an engine from before that gate has nothing to check them with
if(EXISTS "${_hub_engine_dir}/tools/gates/asset_licences.py")
    add_test(NAME hub.asset_licences COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_asset_licences.py" --engine "${_hub_engine_dir}" --root "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
# an engine-like folder inside the tree never reaches a gate, a violation in the Hub's own folder still does
add_test(NAME hub.gate_scope COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_gate_scope.py" "${_hub_engine_dir}")
# the release run's steps and the setup program's bytes (docs/development.md "Packaging", "The release run")
add_test(NAME tools.release_source COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/release_source.py" --self-test)
add_test(NAME tools.hub_release COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/hub_release.py" --self-test)
add_test(NAME tools.windows_program COMMAND "${Python3_EXECUTABLE}" -I -X utf8 "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/windows_program.py" --self-test)
get_property(_hub_tests DIRECTORY PROPERTY TESTS)
set_tests_properties(${_hub_tests} PROPERTIES LABELS hub TIMEOUT 600)
