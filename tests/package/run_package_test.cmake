# Installs an EasyC build tree into a scratch prefix and checks that a
# separate project can use it: through find_package(easyc) and, where
# pkg-config exists, through easyc.pc and easyc-static.pc. The install is then
# moved to a second prefix and used again, to check that it is relocatable.
#
#   cmake -DBUILD_DIR=... -DSOURCE_DIR=... -DWORK_DIR=... -DGENERATOR=...
#         -DC_COMPILER=... [-DCONFIG=...] [-DPKG_CONFIG=...]
#         [-DSANITIZE_FLAGS=...] -P run_package_test.cmake

function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(NOT rc EQUAL 0)
        string(REPLACE ";" " " cmd "${ARGN}")
        message(FATAL_ERROR "failed (${rc}): ${cmd}\n${out}")
    endif()
    set(last_output "${out}" PARENT_SCOPE)
endfunction()

# Build the consumer in the producer's configuration (none for a
# single-config build without CMAKE_BUILD_TYPE).
set(config_args "")
if(CONFIG)
    set(config_args --config ${CONFIG})
endif()
set(consumer_src ${SOURCE_DIR}/tests/package/consumer)

file(REMOVE_RECURSE ${WORK_DIR})
run(${CMAKE_COMMAND} --install ${BUILD_DIR} ${config_args} --prefix ${WORK_DIR}/prefix)

foreach(f include/easyc.h)
    if(NOT EXISTS ${WORK_DIR}/prefix/${f})
        message(FATAL_ERROR "not installed: ${f}")
    endif()
endforeach()

function(check_consumer prefix tag)
    set(bin ${WORK_DIR}/consumer-${tag})
    set(args -S ${consumer_src} -B ${bin} -G ${GENERATOR}
             -DCMAKE_C_COMPILER=${C_COMPILER}
             -DCMAKE_PREFIX_PATH=${prefix} -DCMAKE_BUILD_TYPE=${CONFIG}
             "-DCMAKE_C_FLAGS=${SANITIZE_FLAGS}" "-DCMAKE_EXE_LINKER_FLAGS=${SANITIZE_FLAGS}")
    run(${CMAKE_COMMAND} ${args})
    run(${CMAKE_COMMAND} --build ${bin} ${config_args})

    set(exes consumer_static consumer_default)
    if(PKG_CONFIG)
        # Only the installed .pc files may be found.
        file(GLOB pcdirs LIST_DIRECTORIES true ${prefix}/*/pkgconfig ${prefix}/*/*/pkgconfig)
        string(REPLACE ";" ":" pcdirs "${pcdirs}")
        set(ENV{PKG_CONFIG_LIBDIR} "${pcdirs}")
        set(ENV{PKG_CONFIG_PATH} "")
        foreach(pc easyc easyc-static)
            run(${PKG_CONFIG} --cflags --libs ${pc})
            separate_arguments(flags UNIX_COMMAND "${last_output}")
            run(${PKG_CONFIG} --variable=libdir ${pc})
            string(STRIP "${last_output}" libdir)
            set(exe consumer_pc_${pc})
            run(${C_COMPILER} ${SANITIZE_FLAGS} ${consumer_src}/main.c ${flags} -Wl,-rpath,${libdir}
                -o ${bin}/${exe})
            list(APPEND exes ${exe})
        endforeach()
    endif()
    foreach(exe IN LISTS exes)
        file(GLOB_RECURSE found ${bin}/${exe} ${bin}/${exe}.exe ${bin}/${exe}.js)
        list(FILTER found EXCLUDE REGEX "CMakeFiles")
        if(NOT found)
            message(FATAL_ERROR "${tag}: ${exe} was not built")
        endif()
        list(GET found 0 exe_path)
        run(${exe_path})
        if(NOT last_output MATCHES "add\\(40, 2\\) = 42")
            message(FATAL_ERROR "${tag}: unexpected output from ${exe}:\n${last_output}")
        endif()
        message(STATUS "${tag}: ${exe}: ${last_output}")
    endforeach()
endfunction()

check_consumer(${WORK_DIR}/prefix installed)
file(RENAME ${WORK_DIR}/prefix ${WORK_DIR}/moved)
check_consumer(${WORK_DIR}/moved moved)
message("package test passed")
