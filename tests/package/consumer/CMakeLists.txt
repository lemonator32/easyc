# Builds tests/package/consumer/main.c against an installed EasyC, once for
# the CMake package. (pkg-config is tested by compiling it directly.). Configured by tests/package/run_package_test.cmake.
cmake_minimum_required(VERSION 3.21)
project(easyc_consumer LANGUAGES C)

find_package(easyc 0.1 REQUIRED COMPONENTS static)

add_executable(consumer_static main.c)
target_link_libraries(consumer_static PRIVATE easyc::static)

add_executable(consumer_default main.c)
target_link_libraries(consumer_default PRIVATE easyc::easyc)
if(TARGET easyc::shared)
    get_target_property(type easyc::shared TYPE)
    if(NOT type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "easyc::shared is a ${type}")
    endif()
    if(WIN32)
        add_custom_command(TARGET consumer_default POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:consumer_default> $<TARGET_FILE_DIR:consumer_default>
            COMMAND_EXPAND_LISTS)
    endif()
endif()
