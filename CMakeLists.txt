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
option(EC_GC_STRESS    "Collect garbage on every allocation (debug aid)" OFF)
option(EC_FUZZ         "Build libFuzzer targets (clang only; combine with EC_SANITIZE)" OFF)
set(EC_SANITIZE "" CACHE STRING "Sanitizers to enable, e.g. address,undefined (MSVC: address only)")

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

if(EC_SANITIZE)
    if(MSVC)
        add_compile_options(/fsanitize=address)
    else()
        add_compile_options(-fsanitize=${EC_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=all)
        add_link_options(-fsanitize=${EC_SANITIZE})
    endif()
endif()

# Executables that must run under Node (Emscripten) need real filesystem
# access and must propagate main's exit code.
function(ec_configure_executable target)
    target_link_libraries(${target} PRIVATE ec_warnings)
    # The parser recurses up to EC_MAX_NESTING levels; the 64 KiB default
    # WebAssembly stack is too small for that in unoptimized builds.
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=1048576)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "WASI")
        target_link_options(${target} PRIVATE -Wl,-z,stack-size=1048576)
    endif()
endfunction()

# ---- library -------------------------------------------------------------------

set(EC_LIB_SOURCES
    src/core/alloc.c
    src/core/arena.c
    src/core/diag.c
    src/front/lexer.c
    src/front/ast.c
    src/front/parse_util.c
    src/front/parse_type.c
    src/front/parse_expr.c
    src/front/parse_stmt.c
    src/front/parse_decl.c
    src/api/easyc.c)

function(ec_configure_library target)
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
    add_executable(easyc_cli cli/main.c ${EC_TERM_SOURCE})
    set_target_properties(easyc_cli PROPERTIES OUTPUT_NAME easyc)
    target_link_libraries(easyc_cli PRIVATE easyc_static easyc_host)
    ec_configure_executable(easyc_cli)
endif()

# ---- install -----------------------------------------------------------------------

include(GNUInstallDirs)
install(FILES include/easyc.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS easyc_static)
if(EC_BUILD_SHARED)
    install(TARGETS easyc_shared)
endif()
if(EC_BUILD_CLI)
    install(TARGETS easyc_cli)
endif()

# ---- tests -------------------------------------------------------------------------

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
        tests/unit/test_diag.c
        tests/unit/test_lexer.c
        tests/unit/test_parser.c)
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

    # Golden language tests: one CTest test per tests/lang/**/*.ec file.
    add_executable(ec_lang_runner tests/runner/lang_runner.c)
    target_link_libraries(ec_lang_runner PRIVATE easyc_static easyc_host)
    ec_configure_executable(ec_lang_runner)

    file(GLOB_RECURSE EC_LANG_TESTS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/lang/*.ec)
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

        add_test(NAME cli/check-ok
            COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/lang/parse/declarations.ec)

        add_test(NAME cli/check-reports-diagnostics
            COMMAND easyc_cli check --no-color ${PROJECT_SOURCE_DIR}/tests/cli/syntax_error.ec)
        set_tests_properties(cli/check-reports-diagnostics PROPERTIES
            PASS_REGULAR_EXPRESSION "syntax_error\\.ec:3:13: error: expected an expression, found ';'.* 3 \\|     let x = ;.*   \\|             \\^")

        add_test(NAME cli/check-exit-code
            COMMAND easyc_cli check ${PROJECT_SOURCE_DIR}/tests/cli/syntax_error.ec)
        set_tests_properties(cli/check-exit-code PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli/dump-ast
            COMMAND easyc_cli check --dump-ast ${PROJECT_SOURCE_DIR}/tests/cli/hello.ec)
        set_tests_properties(cli/dump-ast PROPERTIES
            PASS_REGULAR_EXPRESSION "Module @1:1-3:2.*  FnDecl main @1:1-3:2.*    ret: TypeBuiltin int @1:4-1:7")
    endif()

    # Fuzz smoke test: feed every golden file, truncated and mutated, through
    # the front end. The real libFuzzer target is built with EC_FUZZ (clang).
    add_executable(ec_fuzz_smoke tests/fuzz/fuzz_check.c tests/fuzz/smoke_main.c)
    target_link_libraries(ec_fuzz_smoke PRIVATE easyc_static easyc_host)
    ec_configure_executable(ec_fuzz_smoke)
    add_test(NAME fuzz/smoke COMMAND ec_fuzz_smoke ${EC_LANG_TESTS})

    if(EC_FUZZ)
        add_executable(ec_fuzz_check tests/fuzz/fuzz_check.c)
        target_link_libraries(ec_fuzz_check PRIVATE easyc_static ec_warnings)
        target_compile_options(ec_fuzz_check PRIVATE -fsanitize=fuzzer)
        target_link_options(ec_fuzz_check PRIVATE -fsanitize=fuzzer)
    endif()
endif()
