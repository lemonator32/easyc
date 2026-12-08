cmake_minimum_required(VERSION 3.21)

project(easyc
    VERSION 0.1.0
    DESCRIPTION "EasyC: an embeddable, statically typed scripting language with C-style syntax"
    LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(EMSCRIPTEN OR CMAKE_SYSTEM_NAME STREQUAL "WASI")
    set(EC_WASM ON)
else()
    set(EC_WASM OFF)
endif()

if(EC_WASM)
    set(EC_SHARED_DEFAULT OFF)
else()
    set(EC_SHARED_DEFAULT ON)
endif()

option(EC_BUILD_SHARED "Build the shared library" ${EC_SHARED_DEFAULT})
option(EC_BUILD_CLI    "Build the easyc command-line tool" ON)
option(EC_BUILD_TESTS  "Build the test suite" ${PROJECT_IS_TOP_LEVEL})
option(EC_WERROR       "Treat compiler warnings as errors" OFF)
option(EC_BUILD_EXAMPLES "Build the example host applications" ${PROJECT_IS_TOP_LEVEL})
option(EC_GC_STRESS    "Collect garbage on every allocation (debug aid)" OFF)
set(EC_SANITIZE "" CACHE STRING "Sanitizers to enable, e.g. address,undefined (MSVC: address only)")

# Tests run under Node with V8's baseline compiler only. Its optimizing
# compiler takes about 470 MB per process to compile the interpreter loop
# (a single large function, compiled twice: with and without debug checks),
# so every test would peak at about 550 MB instead of 80 MB, and a parallel
# `ctest -j` can exhaust a small machine's memory. Whether V8 optimizes the
# code correctly is not what these tests check. Set before any target is
# created: targets copy the emulator when they are created.
if(EMSCRIPTEN AND CMAKE_CROSSCOMPILING_EMULATOR AND
   NOT CMAKE_CROSSCOMPILING_EMULATOR MATCHES "--liftoff-only")
    execute_process(COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} --liftoff-only -e 0
                    RESULT_VARIABLE ec_liftoff_rc OUTPUT_QUIET ERROR_QUIET)
    if(ec_liftoff_rc EQUAL 0)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${CMAKE_CROSSCOMPILING_EMULATOR};--liftoff-only")
    endif()
endif()

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/bin)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/lib)
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/lib)
endif()

# ---- warnings and sanitizers -------------------------------------------------

add_library(ec_warnings INTERFACE)
if(MSVC)
    target_compile_options(ec_warnings INTERFACE /W4 /utf-8 $<$<BOOL:${EC_WERROR}>:/WX>)
    target_compile_definitions(ec_warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(ec_warnings INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wvla -Wstrict-prototypes
        $<$<BOOL:${EC_WERROR}>:-Werror>)
endif()

set(EC_SANITIZE_FLAGS "")   # also passed to the package test's consumer
if(EC_SANITIZE)
    if(MSVC)
        set(EC_SANITIZE_FLAGS /fsanitize=address)
        add_compile_options(/fsanitize=address)
    else()
        set(EC_SANITIZE_FLAGS "-fsanitize=${EC_SANITIZE}")
        add_compile_options(-fsanitize=${EC_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_link_options(-fsanitize=${EC_SANITIZE})
    endif()
endif()

# Executables that must run under Node (Emscripten) need real filesystem
# access and must propagate main's exit code.
function(ec_configure_executable target)
    target_link_libraries(${target} PRIVATE ec_warnings)
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
    endif()
endfunction()

# ---- library -------------------------------------------------------------------

set(EC_LIB_SOURCES
    src/core/alloc.c
    src/core/arena.c
    src/core/diag.c
    src/core/ptrmap.c
    src/core/vec.c
    src/front/intern.c
    src/front/lexer.c
    src/front/parser.c
    src/sema/types.c
    src/sema/check.c
    src/compile/compile.c
    src/compile/xsig.c
    src/compile/disasm.c
    src/vm/map.c
    src/vm/object.c
    src/vm/format.c
    src/vm/show.c
    src/vm/gc.c
    src/vm/stdlib.c
    src/vm/vm.c
    src/api/easyc.c
    src/api/embed.c
    src/api/load.c
    src/api/session.c
    src/api/debug.c)

# The runtime uses <math.h>; some platforms keep it in a separate libm.
include(CheckLibraryExists)
check_library_exists(m floor "" EC_HAVE_LIBM)

function(ec_configure_library target)
    if(EC_HAVE_LIBM)
        target_link_libraries(${target} PUBLIC m)
    endif()
    target_include_directories(${target}
        PUBLIC  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
        PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:ec_warnings>)
    if(EC_GC_STRESS)
        target_compile_definitions(${target} PRIVATE EC_GC_STRESS=1)
    endif()
endfunction()

add_library(easyc_static STATIC ${EC_LIB_SOURCES})
ec_configure_library(easyc_static)
target_compile_definitions(easyc_static PUBLIC EC_STATIC)
if(MSVC)
    # Keep the static .lib from colliding with the DLL's import library.
    set_target_properties(easyc_static PROPERTIES OUTPUT_NAME easyc_static)
else()
    set_target_properties(easyc_static PROPERTIES OUTPUT_NAME easyc)
endif()
add_library(easyc::static ALIAS easyc_static)

if(EC_BUILD_SHARED)
    add_library(easyc_shared SHARED ${EC_LIB_SOURCES})
    ec_configure_library(easyc_shared)
    target_compile_definitions(easyc_shared PRIVATE EC_BUILDING_DLL)
    set_target_properties(easyc_shared PROPERTIES
        OUTPUT_NAME easyc
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
        C_VISIBILITY_PRESET hidden)
    add_library(easyc::shared ALIAS easyc_shared)
endif()

# Optional desktop host helpers (file loading, stdio sinks). Not part of the core.
add_library(easyc_host STATIC src/host/host_fs.c src/host/host_stdio.c)
target_include_directories(easyc_host PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(easyc_host PUBLIC easyc_static PRIVATE ec_warnings)

# ---- CLI ---------------------------------------------------------------------------

if(EC_BUILD_CLI)
    if(WIN32)
        set(EC_TERM_SOURCE cli/term_win.c)
    else()
        set(EC_TERM_SOURCE cli/term_posix.c)
    endif()
    add_executable(easyc_cli cli/main.c cli/debug.c ${EC_TERM_SOURCE})
    set_target_properties(easyc_cli PROPERTIES OUTPUT_NAME easyc)
    target_link_libraries(easyc_cli PRIVATE easyc_static easyc_host)
    ec_configure_executable(easyc_cli)
endif()

# ---- WebAssembly package --------------------------------------------------------

# An npm package (build/<preset>/npm) for browsers, workers and Node: the
# library and wasm/bindings.c compiled to easyc-core.{mjs,wasm}, and the
# JavaScript wrapper wasm/easyc.mjs with its typings. `npm pack` in that
# directory makes the tarball.
if(EMSCRIPTEN)
    set(EC_NPM_DIR ${PROJECT_BINARY_DIR}/npm)
    set(EC_WASM_EXPORTS
        ec_free ec_version ec_status_name ec_memory_used ec_interrupt ec_collect_garbage
        ec_clear_diagnostics ec_load_file ec_set_args ec_run_main ec_init_module ec_resume ec_cancel
        ec_declare ec_call ec_get_top ec_pop ec_push_bool ec_push_int ec_push_double
        ec_push_string ec_type_of ec_to_bool ec_to_int ec_to_double ec_to_string ec_is_null
        ec_push_bytes ec_to_bytes
        ec_last_error ec_session_new ec_session_free ec_session_eval ec_session_type
        ec_session_load ec_session_reset malloc free)
    list(TRANSFORM EC_WASM_EXPORTS PREPEND "_")
    string(REPLACE ";" "," EC_WASM_EXPORTS "${EC_WASM_EXPORTS}")

    add_executable(easyc_wasm wasm/bindings.c)
    target_link_libraries(easyc_wasm PRIVATE easyc_static ec_warnings)
    set_target_properties(easyc_wasm PROPERTIES
        OUTPUT_NAME easyc-core
        SUFFIX .mjs
        RUNTIME_OUTPUT_DIRECTORY ${EC_NPM_DIR})
    target_link_options(easyc_wasm PRIVATE
        --no-entry
        -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createEasyCCore
        -sENVIRONMENT=web,worker,node
        -sFILESYSTEM=0 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB
        "-sEXPORTED_FUNCTIONS=${EC_WASM_EXPORTS}"
        "-sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToUTF8,lengthBytesUTF8,HEAPU8,HEAP32,HEAPU32")

    configure_file(wasm/package.json.in ${EC_NPM_DIR}/package.json @ONLY)
    set(EC_NPM_FILES)
    foreach(f wasm/easyc.mjs wasm/easyc.d.ts wasm/README.md LICENSE)
        get_filename_component(name ${f} NAME)
        add_custom_command(OUTPUT ${EC_NPM_DIR}/${name}
            COMMAND ${CMAKE_COMMAND} -E copy ${PROJECT_SOURCE_DIR}/${f} ${EC_NPM_DIR}/${name}
            DEPENDS ${PROJECT_SOURCE_DIR}/${f}
            VERBATIM)
        list(APPEND EC_NPM_FILES ${EC_NPM_DIR}/${name})
    endforeach()
    add_custom_target(easyc_npm ALL DEPENDS ${EC_NPM_FILES} easyc_wasm)

    # A static web page (build/<preset>/playground): an editor, output and a
    # REPL, running EasyC in a Web Worker. Serve the directory over HTTP.
    set(EC_PLAYGROUND_DIR ${PROJECT_BINARY_DIR}/playground)
    file(GLOB EC_PLAYGROUND_SOURCES CONFIGURE_DEPENDS
        RELATIVE ${PROJECT_SOURCE_DIR}/wasm/playground
        ${PROJECT_SOURCE_DIR}/wasm/playground/*.html
        ${PROJECT_SOURCE_DIR}/wasm/playground/*.css
        ${PROJECT_SOURCE_DIR}/wasm/playground/*.mjs
        ${PROJECT_SOURCE_DIR}/wasm/playground/examples/*.ec)
    set(EC_PLAYGROUND_FILES)
    foreach(f IN LISTS EC_PLAYGROUND_SOURCES)
        add_custom_command(OUTPUT ${EC_PLAYGROUND_DIR}/${f}
            COMMAND ${CMAKE_COMMAND} -E copy ${PROJECT_SOURCE_DIR}/wasm/playground/${f}
                    ${EC_PLAYGROUND_DIR}/${f}
            DEPENDS ${PROJECT_SOURCE_DIR}/wasm/playground/${f}
            VERBATIM)
        list(APPEND EC_PLAYGROUND_FILES ${EC_PLAYGROUND_DIR}/${f})
    endforeach()
    add_custom_command(OUTPUT ${EC_PLAYGROUND_DIR}/easyc.mjs ${EC_PLAYGROUND_DIR}/easyc-core.mjs
                              ${EC_PLAYGROUND_DIR}/easyc-core.wasm
        COMMAND ${CMAKE_COMMAND} -E copy ${EC_NPM_DIR}/easyc.mjs ${EC_NPM_DIR}/easyc-core.mjs
                ${EC_NPM_DIR}/easyc-core.wasm ${EC_PLAYGROUND_DIR}
        DEPENDS easyc_wasm ${EC_NPM_DIR}/easyc.mjs $<TARGET_FILE:easyc_wasm>
        VERBATIM)
    add_custom_target(easyc_playground ALL DEPENDS ${EC_PLAYGROUND_FILES}
        ${EC_PLAYGROUND_DIR}/easyc.mjs ${EC_PLAYGROUND_DIR}/easyc-core.wasm)
endif()

# ---- install -----------------------------------------------------------------------

# Installs the header, the libraries with a CMake package (find_package(easyc)
# gives easyc::static, easyc::shared and easyc::easyc), pkg-config files
# (easyc.pc, easyc-static.pc), the CLI and the documentation. The install tree
# is relocatable, so `cpack` archives of it work wherever they are unpacked.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(EC_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/easyc)
set(EC_PKGCONFIG_DIR ${CMAKE_INSTALL_LIBDIR}/pkgconfig)

# easyc::easyc is the library an application should normally link: the
# shared one when it is built. Mirror the installed package in the build tree.
add_library(easyc_default INTERFACE)
if(EC_BUILD_SHARED)
    target_link_libraries(easyc_default INTERFACE easyc_shared)
else()
    target_link_libraries(easyc_default INTERFACE easyc_static)
endif()
add_library(easyc::easyc ALIAS easyc_default)

set_target_properties(easyc_static PROPERTIES EXPORT_NAME static)
set(EC_INSTALL_LIBS easyc_static)
if(EC_BUILD_SHARED)
    set_target_properties(easyc_shared PROPERTIES EXPORT_NAME shared)
    list(APPEND EC_INSTALL_LIBS easyc_shared)
endif()

install(FILES include/easyc.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT dev)
install(TARGETS ${EC_INSTALL_LIBS}
    EXPORT easycTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT lib
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT lib NAMELINK_COMPONENT dev
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT easycTargets
    NAMESPACE easyc::
    DESTINATION ${EC_CMAKE_DIR}
    COMPONENT dev)

configure_package_config_file(cmake/easycConfig.cmake.in
    ${PROJECT_BINARY_DIR}/easycConfig.cmake
    INSTALL_DESTINATION ${EC_CMAKE_DIR})
# 0.x releases may break compatibility between minor versions.
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(EC_COMPAT SameMinorVersion)
else()
    set(EC_COMPAT SameMajorVersion)
endif()
write_basic_package_version_file(${PROJECT_BINARY_DIR}/easycConfigVersion.cmake
    COMPATIBILITY ${EC_COMPAT})
install(FILES
    ${PROJECT_BINARY_DIR}/easycConfig.cmake
    ${PROJECT_BINARY_DIR}/easycConfigVersion.cmake
    DESTINATION ${EC_CMAKE_DIR}
    COMPONENT dev)

# pkg-config. The prefix is found from the .pc file's own location
# (${pcfiledir}) when the install directories are relative, so it stays valid
# if the tree is moved.
if(IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}" OR IS_ABSOLUTE "${CMAKE_INSTALL_INCLUDEDIR}")
    set(EC_PC_PREFIX "${CMAKE_INSTALL_PREFIX}")
    set(EC_PC_LIBDIR "${CMAKE_INSTALL_FULL_LIBDIR}")
    set(EC_PC_INCLUDEDIR "${CMAKE_INSTALL_FULL_INCLUDEDIR}")
else()
    file(RELATIVE_PATH EC_PC_UP "/prefix/${EC_PKGCONFIG_DIR}" "/prefix")
    string(REGEX REPLACE "/$" "" EC_PC_UP "${EC_PC_UP}")
    set(EC_PC_PREFIX "\${pcfiledir}/${EC_PC_UP}")
    set(EC_PC_LIBDIR "\${prefix}/${CMAKE_INSTALL_LIBDIR}")
    set(EC_PC_INCLUDEDIR "\${prefix}/${CMAKE_INSTALL_INCLUDEDIR}")
endif()
set(EC_PC_LIBS_PRIVATE "")
if(EC_HAVE_LIBM)
    set(EC_PC_LIBS_PRIVATE " -lm")
endif()
get_target_property(EC_STATIC_NAME easyc_static OUTPUT_NAME)
set(EC_PC_STATIC_FILE
    "${CMAKE_STATIC_LIBRARY_PREFIX}${EC_STATIC_NAME}${CMAKE_STATIC_LIBRARY_SUFFIX}")
if(EC_BUILD_SHARED)
    set(EC_PC_LIBNAME easyc)
    set(EC_PC_CFLAGS "")
    set(EC_PC_LIBS_EXTRA "")
else()
    # Only the static library is installed: its dependencies are needed
    # even without `pkg-config --static`.
    set(EC_PC_LIBNAME ${EC_STATIC_NAME})
    set(EC_PC_CFLAGS " -DEC_STATIC")
    set(EC_PC_LIBS_EXTRA "${EC_PC_LIBS_PRIVATE}")
endif()
configure_file(cmake/easyc.pc.in ${PROJECT_BINARY_DIR}/easyc.pc @ONLY)
configure_file(cmake/easyc-static.pc.in ${PROJECT_BINARY_DIR}/easyc-static.pc @ONLY)
install(FILES ${PROJECT_BINARY_DIR}/easyc.pc ${PROJECT_BINARY_DIR}/easyc-static.pc
    DESTINATION ${EC_PKGCONFIG_DIR}
    COMPONENT dev)

if(EC_BUILD_CLI)
    install(TARGETS easyc_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT cli)
endif()
install(FILES LICENSE README.md docs/EMBEDDING.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
    COMPONENT dev)

# Release archives: `cpack` in a build directory (Release builds recommended).
# Not when EasyC is a subproject, where packaging is the parent's business.
if(PROJECT_IS_TOP_LEVEL)
    set(CPACK_PACKAGE_NAME easyc)
    set(CPACK_PACKAGE_VENDOR "EasyC")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "${PROJECT_DESCRIPTION}")
    set(CPACK_RESOURCE_FILE_LICENSE ${PROJECT_SOURCE_DIR}/LICENSE)
    set(CPACK_PACKAGE_FILE_NAME
        "easyc-${PROJECT_VERSION}-${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
    if(WIN32)
        set(CPACK_GENERATOR ZIP)
    else()
        set(CPACK_GENERATOR TGZ)
    endif()
    set(CPACK_SOURCE_GENERATOR TGZ)
    set(CPACK_SOURCE_IGNORE_FILES "/\\\\.git/" "/build/" "/out/" "CMakeUserPresets\\\\.json")
    include(CPack)
endif()

# ---- tests -------------------------------------------------------------------------

# ---- examples --------------------------------------------------------------

# A small application that embeds EasyC through the public API only.
if(EC_BUILD_EXAMPLES)
    add_executable(robot_host examples/robot/robot_host.c)
    target_link_libraries(robot_host PRIVATE easyc_static)
    ec_configure_executable(robot_host)

    add_executable(scheduler_host examples/scheduler/scheduler_host.c)
    target_link_libraries(scheduler_host PRIVATE easyc_static)
    ec_configure_executable(scheduler_host)

    add_executable(warehouse_host examples/warehouse/warehouse_host.c)
    target_link_libraries(warehouse_host PRIVATE easyc_static)
    ec_configure_executable(warehouse_host)
endif()

if(EC_BUILD_TESTS)
    enable_testing()

    add_library(ec_testsupport STATIC tests/support/ectest.c)
    target_include_directories(ec_testsupport PUBLIC tests/support)
    target_link_libraries(ec_testsupport PRIVATE ec_warnings)

    # Unit tests reach into internal headers, so they link the static library.
    add_executable(ec_unit_tests
        tests/unit/test_main.c
        tests/unit/test_alloc.c
        tests/unit/test_ckd.c
        tests/unit/test_diag.c)
    target_include_directories(ec_unit_tests PRIVATE src)
    target_link_libraries(ec_unit_tests PRIVATE easyc_static ec_testsupport)
    ec_configure_executable(ec_unit_tests)
    add_test(NAME unit COMMAND ec_unit_tests)

    # API tests use only easyc.h; against the shared library they also verify exports.
    add_executable(ec_api_tests tests/api/test_api.c)
    if(EC_BUILD_SHARED)
        target_link_libraries(ec_api_tests PRIVATE easyc_shared ec_testsupport)
    else()
        target_link_libraries(ec_api_tests PRIVATE easyc_static ec_testsupport)
    endif()
    ec_configure_executable(ec_api_tests)
    add_test(NAME api COMMAND ec_api_tests)

    add_executable(ec_host_tests tests/api/test_host.c)
    if(EC_BUILD_SHARED)
        target_link_libraries(ec_host_tests PRIVATE easyc_shared ec_testsupport)
    else()
        target_link_libraries(ec_host_tests PRIVATE easyc_static ec_testsupport)
    endif()
    ec_configure_executable(ec_host_tests)
    add_test(NAME host COMMAND ec_host_tests)

    add_executable(ec_debug_tests tests/api/test_debug.c)
    if(EC_BUILD_SHARED)
        target_link_libraries(ec_debug_tests PRIVATE easyc_shared ec_testsupport)
    else()
        target_link_libraries(ec_debug_tests PRIVATE easyc_static ec_testsupport)
    endif()
    ec_configure_executable(ec_debug_tests)
    add_test(NAME debug COMMAND ec_debug_tests)

    # Golden language tests: one CTest test per tests/lang/**/*.ec file.
    add_executable(ec_lang_runner tests/runner/lang_runner.c)
    target_link_libraries(ec_lang_runner PRIVATE easyc_static easyc_host)
    ec_configure_executable(ec_lang_runner)

    file(GLOB_RECURSE EC_LANG_TESTS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/lang/*.ec)
    # Files in directories named _* are imported by tests, not tests themselves.
    list(FILTER EC_LANG_TESTS EXCLUDE REGEX "/_[^/]*/")
    foreach(test_file IN LISTS EC_LANG_TESTS)
        file(RELATIVE_PATH test_rel ${PROJECT_SOURCE_DIR}/tests/lang ${test_file})
        add_test(NAME lang/${test_rel} COMMAND ec_lang_runner ${test_file})
        set_tests_properties(lang/${test_rel} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()

    if(EC_BUILD_CLI)
        add_test(NAME cli/version COMMAND easyc_cli --version)
        set_tests_properties(cli/version PROPERTIES
            PASS_REGULAR_EXPRESSION "^easyc ${PROJECT_VERSION}")

        add_test(NAME cli/usage-error COMMAND easyc_cli)
        set_tests_properties(cli/usage-error PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli/missing-file COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/no-such-file.ec)
        set_tests_properties(cli/missing-file PROPERTIES
            WILL_FAIL TRUE)

        add_test(NAME cli/check-reports-diagnostics
            COMMAND easyc_cli check --no-color ${PROJECT_SOURCE_DIR}/tests/cli/type_error.ec)
        set_tests_properties(cli/check-reports-diagnostics PROPERTIES
            PASS_REGULAR_EXPRESSION "type_error\\.ec:3:13: error: cannot convert 'string' to 'int'")

        add_test(NAME cli/check-ok COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)

        add_test(NAME cli/run COMMAND easyc_cli ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/run PROPERTIES PASS_REGULAR_EXPRESSION "^Hello, EasyC!")

        # A file without main is a script: its top-level code runs.
        add_test(NAME cli/run-script COMMAND easyc_cli ${PROJECT_SOURCE_DIR}/tests/cli/script.ec)
        set_tests_properties(cli/run-script PROPERTIES PASS_REGULAR_EXPRESSION "^\\(0, 0\\)\n\\(3, 4\\)")

        # main's return value is the process exit code.
        add_test(NAME cli/exit-code COMMAND easyc_cli run ${PROJECT_SOURCE_DIR}/tests/cli/exit3.ec)
        set_tests_properties(cli/exit-code PROPERTIES WILL_FAIL TRUE)

        # An uncaught error prints the message and a stack trace.
        add_test(NAME cli/runtime-error COMMAND easyc_cli ${PROJECT_SOURCE_DIR}/tests/cli/runtime_error.ec)
        set_tests_properties(cli/runtime-error PROPERTIES
            PASS_REGULAR_EXPRESSION "runtime_error\\.ec:4:12: error: division by zero.*at divide.*at main")

        add_test(NAME cli/host-constants COMMAND easyc_cli ${PROJECT_SOURCE_DIR}/tests/cli/host_constants.ec)
        set_tests_properties(cli/host-constants PROPERTIES PASS_REGULAR_EXPRESSION "^platforms: 1")

        # -I adds a directory to search for imported files.
        add_test(NAME cli/imports
            COMMAND easyc_cli run -I ${PROJECT_SOURCE_DIR}/tests/cli/_inc ${PROJECT_SOURCE_DIR}/tests/cli/imports.ec)
        set_tests_properties(cli/imports PROPERTIES
            PASS_REGULAR_EXPRESSION "^Hello, CLI, from an imported file!")
        add_test(NAME cli/imports-not-found COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/cli/imports.ec)
        set_tests_properties(cli/imports-not-found PROPERTIES
            PASS_REGULAR_EXPRESSION "imports\\.ec:2:8: error: cannot find imported file 'greeting'")

        # Errors in an imported file show that file's source.
        add_test(NAME cli/import-error
            COMMAND easyc_cli check --no-color ${PROJECT_SOURCE_DIR}/tests/cli/import_error.ec)
        set_tests_properties(cli/import-error PROPERTIES
            PASS_REGULAR_EXPRESSION "bad_lib\\.ec:2:12: error: undeclared identifier 'missing_name'\n.*return missing_name")

        # The REPL reads standard input; without a terminal it prints no prompts.
        # The emulator (node, wasmtime) is a list; pass it '|'-separated.
        string(REPLACE ";" "|" EC_EMULATOR_ARG "${CMAKE_CROSSCOMPILING_EMULATOR}")
        add_test(NAME cli/repl
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:easyc_cli> -DARGS=repl\;--no-color
                    "-DEMULATOR=${EC_EMULATOR_ARG}"
                    -DINPUT=${PROJECT_SOURCE_DIR}/tests/cli/repl_session.txt
                    -P ${PROJECT_SOURCE_DIR}/tests/cli/run_with_input.cmake)
        set_tests_properties(cli/repl PROPERTIES
            PASS_REGULAR_EXPRESSION "42 : int\nPoint{ \\.x = 1, \\.y = 2 } : Point\n1600 : int\nbool\nprinted 9\nfunction sq [^\n]*\n[^\n]* MUL .*undeclared identifier 'undefined_name'.*unknown command ':nonsense'[^\n]*\nexit: 0")

        add_test(NAME cli/defines
            COMMAND easyc_cli run "-DNAME=say \"hi\"" -DVERBOSE -D LIMIT=-7 -DSCALE=2.5
                    -DBIG=5000000000 -DQUIET=false ${PROJECT_SOURCE_DIR}/tests/cli/defines.ec)
        set_tests_properties(cli/defines PROPERTIES PASS_REGULAR_EXPRESSION
            "^name=\\[say \"hi\"\\] verbose=yes quiet=no limit=-7 scale=2.50 big=5000000000")
        add_test(NAME cli/define-bad-name COMMAND easyc_cli run -D2x=1 ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/define-bad-name PROPERTIES
            PASS_REGULAR_EXPRESSION "'2x' is not a valid name")
        add_test(NAME cli/define-missing COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/cli/defines.ec)
        set_tests_properties(cli/define-missing PROPERTIES
            PASS_REGULAR_EXPRESSION "undeclared identifier 'NAME'")

        add_test(NAME cli/no-io-discards-output COMMAND easyc_cli run --no-io ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/no-io-discards-output PROPERTIES FAIL_REGULAR_EXPRESSION "Hello")
        add_test(NAME cli/no-io-blocks-imports
            COMMAND easyc_cli check --no-io -I ${PROJECT_SOURCE_DIR}/tests/cli/_inc ${PROJECT_SOURCE_DIR}/tests/cli/imports.ec)
        set_tests_properties(cli/no-io-blocks-imports PROPERTIES
            PASS_REGULAR_EXPRESSION "cannot import 'greeting': file access is disabled")

        add_test(NAME cli/gc-stress
            COMMAND easyc_cli run --gc-stress -I ${PROJECT_SOURCE_DIR}/tests/cli/_inc ${PROJECT_SOURCE_DIR}/tests/cli/imports.ec)
        set_tests_properties(cli/gc-stress PROPERTIES PASS_REGULAR_EXPRESSION "^Hello, CLI")
        add_test(NAME cli/disasm COMMAND easyc_cli disasm ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/disasm PROPERTIES PASS_REGULAR_EXPRESSION
            "^function main [^\n]*hello\\.ec\n[^\n]* PRINT [^\n]*\"Hello, EasyC!\"\n")
        add_test(NAME cli/disasm-no-function
            COMMAND easyc_cli disasm --no-color ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec nope)
        set_tests_properties(cli/disasm-no-function PROPERTIES
            PASS_REGULAR_EXPRESSION "error: no function 'nope' in '[^']*hello\\.ec'")

        # Editors: diagnostics as JSON, and unsaved buffers on standard input.
        add_test(NAME cli/check-json COMMAND easyc_cli check --json ${PROJECT_SOURCE_DIR}/tests/cli/type_error.ec)
        set_tests_properties(cli/check-json PROPERTIES PASS_REGULAR_EXPRESSION
            "^\\{\"file\":\"[^\"]*type_error\\.ec\",\"ok\":false,\"diagnostics\":\\[\\{\"severity\":\"error\",\"file\":\"[^\"]*type_error\\.ec\",\"line\":3,\"col\":13,\"endLine\":3,\"endCol\":14,\"message\":\"cannot convert 'string' to 'int'")
        add_test(NAME cli/check-stdin
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:easyc_cli>
                    "-DARGS=check|--json|--name=${PROJECT_SOURCE_DIR}/tests/cli/buffer.ec|-"
                    "-DEMULATOR=${EC_EMULATOR_ARG}"
                    -DINPUT=${PROJECT_SOURCE_DIR}/tests/cli/imports.ec
                    -P ${PROJECT_SOURCE_DIR}/tests/cli/run_with_input.cmake)
        set_tests_properties(cli/check-stdin PROPERTIES PASS_REGULAR_EXPRESSION
            "buffer\\.ec\".*cannot find imported file 'greeting'.*exit: 65")
        add_test(NAME cli/json-only-check COMMAND easyc_cli run --json ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/json-only-check PROPERTIES PASS_REGULAR_EXPRESSION "only supported by check")

        # The debugger reads commands from standard input (echoed without a terminal).
        add_test(NAME cli/debug
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:easyc_cli> "-DARGS=debug|--no-color|${PROJECT_SOURCE_DIR}/tests/cli/debug.ec"
                    "-DEMULATOR=${EC_EMULATOR_ARG}"
                    -DINPUT=${PROJECT_SOURCE_DIR}/tests/cli/debug_session.txt
                    -P ${PROJECT_SOURCE_DIR}/tests/cli/run_with_input.cmake)
        set_tests_properties(cli/debug PROPERTIES PASS_REGULAR_EXPRESSION
            "^main \\(debug\\.ec:11\\)\n=> 11 +int total = 0;\n\\(edb\\) next\n.*\\(edb\\) step\nadd \\(debug\\.ec:5\\)\n=> 5 +int s = a \\+ b;\n\\(edb\\) bt\n> #0  add \\(debug\\.ec:5\\)\n  #1  main \\(debug\\.ec:13\\)\n.*total = 0 : int\ni = 0 : int\n.*\\(edb\\) finish\nmain \\(debug\\.ec:13\\)\n.*Breakpoint 2, add \\(debug\\.ec:5\\).*Breakpoint 1, add \\(debug\\.ec:7\\).*s = 1 : int\n.*calls = 2 : int\n.*no variable 'nothing' in scope.*=> 7 +return s;.*   18    }\n.*unknown command 'nonsense'.*total 3\nError raised: index 3 is out of range for an array of length 2 \\(uncaught\\)\nmain \\(debug\\.ec:17\\).*total = 3 : int\n.*debug\\.ec:17:12: error: index 3 is out of range.*exit: 70")
        add_test(NAME cli/debug-quit
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:easyc_cli> "-DARGS=debug|${PROJECT_SOURCE_DIR}/tests/cli/debug.ec"
                    "-DEMULATOR=${EC_EMULATOR_ARG}"
                    -DINPUT=${PROJECT_SOURCE_DIR}/tests/cli/debug_quit.txt
                    -P ${PROJECT_SOURCE_DIR}/tests/cli/run_with_input.cmake)
        set_tests_properties(cli/debug-quit PROPERTIES PASS_REGULAR_EXPRESSION
            "\\(edb\\) quit\nProgram stopped\.\nexit: 0")
        set_tests_properties(cli/debug-quit PROPERTIES FAIL_REGULAR_EXPRESSION "error")
        add_test(NAME cli/debug-stdin COMMAND easyc_cli debug -)
        set_tests_properties(cli/debug-stdin PROPERTIES PASS_REGULAR_EXPRESSION
            "reads its commands from standard input")

        add_test(NAME cli/instruction-limit
            COMMAND easyc_cli run --max-instructions=1000 ${PROJECT_SOURCE_DIR}/tests/cli/forever.ec)
        set_tests_properties(cli/instruction-limit PROPERTIES
            PASS_REGULAR_EXPRESSION "instruction limit exceeded")
    endif()

    # The VS Code extension: grammar and diagnostics, against this easyc.
    if(EC_BUILD_CLI AND NOT EC_WASM AND NOT CMAKE_CROSSCOMPILING)
        find_program(EC_NODE_EXECUTABLE NAMES node nodejs)
        mark_as_advanced(EC_NODE_EXECUTABLE)
        if(EC_NODE_EXECUTABLE)
            add_test(NAME editors/vscode
                COMMAND ${EC_NODE_EXECUTABLE} ${PROJECT_SOURCE_DIR}/editors/vscode/test/extension.test.mjs
                        $<TARGET_FILE:easyc_cli>)
            set_tests_properties(editors/vscode PROPERTIES TIMEOUT 120)
        endif()
    endif()

    # Install into a scratch prefix and build a separate project against it.
    if(NOT EC_WASM AND NOT CMAKE_CROSSCOMPILING)
        set(EC_TEST_PKG_CONFIG "")
        if(NOT MSVC)
            find_program(EC_PKG_CONFIG_EXECUTABLE NAMES pkgconf pkg-config)
            mark_as_advanced(EC_PKG_CONFIG_EXECUTABLE)
            if(EC_PKG_CONFIG_EXECUTABLE)
                set(EC_TEST_PKG_CONFIG ${EC_PKG_CONFIG_EXECUTABLE})
            endif()
        endif()
        add_test(NAME package/install-and-consume
            COMMAND ${CMAKE_COMMAND}
                    -DBUILD_DIR=${PROJECT_BINARY_DIR}
                    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
                    -DWORK_DIR=${PROJECT_BINARY_DIR}/package-test
                    -DGENERATOR=${CMAKE_GENERATOR}
                    -DC_COMPILER=${CMAKE_C_COMPILER}
                    -DCONFIG=$<CONFIG>
                    -DPKG_CONFIG=${EC_TEST_PKG_CONFIG}
                    "-DSANITIZE_FLAGS=${EC_SANITIZE_FLAGS}"
                    -P ${PROJECT_SOURCE_DIR}/tests/package/run_package_test.cmake)
        set_tests_properties(package/install-and-consume PROPERTIES
            PASS_REGULAR_EXPRESSION "package test passed"
            TIMEOUT 300)
    endif()

    # The JavaScript package, under Node (the Emscripten toolchain's emulator).
    if(EMSCRIPTEN AND CMAKE_CROSSCOMPILING_EMULATOR)
        add_test(NAME wasm/js
            COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR}
                    ${PROJECT_SOURCE_DIR}/wasm/test/easyc.test.mjs ${EC_NPM_DIR})
        set_tests_properties(wasm/js PROPERTIES TIMEOUT 120)
        add_test(NAME wasm/playground
            COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR}
                    ${PROJECT_SOURCE_DIR}/wasm/test/playground.test.mjs ${EC_NPM_DIR})
        set_tests_properties(wasm/playground PROPERTIES TIMEOUT 120)
    endif()

    if(EC_BUILD_EXAMPLES)
        add_test(NAME examples/robot
            COMMAND robot_host ${PROJECT_SOURCE_DIR}/examples/robot/robot.ec)
        set_tests_properties(examples/robot PROPERTIES PASS_REGULAR_EXPRESSION
            "script robot: Rover-3\n.*tick 2: moved \\+3 to 6 \\(energy 1\\)\n  \\[robot\\] battery low: 1 of 7 left\n.*tick 3: cannot move: needs 2 energy, has 1\n.*robot at x=6 with energy 1\nscore: 253\nscore failed: seconds must be positive \\(code 2\\) at line 50\n$")
        set(EC_AGENTS ${PROJECT_SOURCE_DIR}/examples/scheduler/agents)
        add_test(NAME examples/scheduler
            COMMAND scheduler_host ${EC_AGENTS}/producer.ec ${EC_AGENTS}/consumer.ec
                    ${EC_AGENTS}/spinner.ec ${EC_AGENTS}/hog.ec ${EC_AGENTS}/buggy.ec)
        set_tests_properties(examples/scheduler PROPERTIES PASS_REGULAR_EXPRESSION
            "producer \\| sent 1\n.*consumer \\| got 1\n.*hog      \\* stopped: memory limit \\(1024 KiB\\) exceeded\nbuggy    \\* failed: index 3 is out of range for a slice of length 3 \\(line 4\\)\n    at average \\([^)]*buggy\\.ec:4:48\\)\n    at main .*consumer \\| got 25\n.*producer \\* finished with exit code 0.*consumer \\| received 5 numbers, total 55\nconsumer \\* finished with exit code 55.*spinner  \\* stopped: used its CPU allowance \\(300 x 1000 instructions\\)\nall agents done after 300 rounds\n")
        string(REPLACE ";" "|" EC_EMULATOR_ARG2 "${CMAKE_CROSSCOMPILING_EMULATOR}")
        set(EC_WAREHOUSE ${PROJECT_SOURCE_DIR}/examples/warehouse)
        add_test(NAME examples/warehouse
            COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:warehouse_host>
                    "-DARGS=${EC_WAREHOUSE}/rules_v1.ec|${EC_WAREHOUSE}/rules_v2.ec"
                    "-DEMULATOR=${EC_EMULATOR_ARG2}"
                    -DINPUT=${EC_WAREHOUSE}/console.txt
                    -P ${PROJECT_SOURCE_DIR}/tests/cli/run_with_input.cmake)
        set_tests_properties(examples/warehouse PROPERTIES PASS_REGULAR_EXPRESSION
            "quote 3 bolt: 0\\.75\nquote 20 nut: 2\\.00\nquote 9 bolt refused: only 4 bolt in stock \\(code 2\\)\n\\+-- stock \\(rules v1\\)\n\\| bolt        4\n.*== reloaded rules.*quote 20 nut: 1\\.70\nquote 1 sprocket refused: item_stock of a NULL item \\(code 1\\)\n.*\\| bolt        4  LOW\n.*warning: report 'never closed' was never closed\n.*> item_stock\\(bolt\\)\n34 : int\n> quote\\(bolt, 12\\)\n255 : int\n> find_item\\(\"sprocket\"\\) == NULL\ntrue : bool\n> quote\\(bolt, 0\\)\n[^\n]*rules_v2\\.ec:8:19: error: quantity must be positive\n.*> total\n60 : int\n.*cannot convert integer constant to 'Item \\*'.*reports never closed: 1\nexit: 0")
    endif()
endif()
