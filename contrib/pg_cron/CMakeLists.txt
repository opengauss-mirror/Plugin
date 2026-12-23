# Build the native C++ module with the kernel toolchain.
# Standalone builds run in this directory and locate the CMake-built kernel
# source tree through CODE_BASE (set by the openGauss build environment).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16.5)
    if(DEFINED ENV{CODE_BASE})
        set(PROJECT_OPENGS_DIR "$ENV{CODE_BASE}")
    else()
        set(PROJECT_OPENGS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
    endif()
    load_cache("${PROJECT_OPENGS_DIR}/tmp_build" READ_WITH_PREFIX "" CMAKE_CXX_COMPILER CMAKE_INSTALL_PREFIX USE_SSL ENABLE_OPENSSL3)
    execute_process(COMMAND "${CMAKE_INSTALL_PREFIX}/bin/pg_config" --cflags
        OUTPUT_VARIABLE server_flags RESULT_VARIABLE status)
    if(NOT status EQUAL 0 OR NOT DEFINED ENV{THIRD_BIN_PATH})
        message(FATAL_ERROR "Build and install openGauss with CMake first and set THIRD_BIN_PATH")
    endif()
    set(CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}" CACHE PATH "Install prefix")
    project(pg_cron LANGUAGES CXX)
    separate_arguments(OPTIMIZE_OPTIONS UNIX_COMMAND "${server_flags}")
    list(REMOVE_ITEM OPTIMIZE_OPTIONS -fPIE -fpie)
    set(LIB_SECURE_OPTIONS -Wno-builtin-macro-redefined)
    set(LIB_LINK_OPTIONS -pthread -Wl,-z,noexecstack -Wl,-z,relro,-z,now)
    set(CMAKE_SKIP_RPATH TRUE)
    set(MACRO_OPTIONS $<$<BOOL:${ENABLE_OPENSSL3}>:ENABLE_OPENSSL3>)
    set(BUILD_TUPLE "${CMAKE_SYSTEM_PROCESSOR}")
    include("${PROJECT_OPENGS_DIR}/cmake/src/build_function.cmake")
    include("${PROJECT_OPENGS_DIR}/cmake/src/set_thirdparty_path.cmake")
    set(PROJECT_INCLUDE_DIR "${PROJECT_OPENGS_DIR}/tmp_build" "${PROJECT_OPENGS_DIR}/src/include"
        ${KERBEROS_INCLUDE_PATH} ${LIBOPENSSL_INCLUDE_PATH} ${ZLIB_INCLUDE_PATH} ${CJSON_INCLUDE_PATH})
    set(PROJECT_SRC_DIR "${PROJECT_OPENGS_DIR}/src")
    set(PROJECT_INCLUDE_DIR ${PROJECT_INCLUDE_DIR} "${PROJECT_SRC_DIR}/include/libpq")
    # pq is an in-tree kernel target; standalone links the built libpq.so instead.
    link_directories("${PROJECT_OPENGS_DIR}/tmp_build/lib")
endif()

set(TGT_pg_cron_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pg_cron.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/job_metadata.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/task_states.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/entry.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/misc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/opengauss.c)
set(TGT_pg_cron_INC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${PROJECT_SRC_DIR}/include/port ${PROJECT_SRC_DIR}/common/interfaces/libpq)
set_source_files_properties(${TGT_pg_cron_SRC} PROPERTIES LANGUAGE CXX)
set(pg_cron_DEFINITIONS ${MACRO_OPTIONS} PG_CRON_OPENGAUSS)
set(pg_cron_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_cron TGT_pg_cron_SRC TGT_pg_cron_INC
    "${pg_cron_DEFINITIONS}" "${pg_cron_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_cron PROPERTIES PREFIX "")
target_link_libraries(pg_cron PRIVATE pq pthread)
install(TARGETS pg_cron DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron.control
    DESTINATION share/postgresql/extension/)

set(cron_upgrades
    pg_cron--1.0--1.1.sql pg_cron--1.1--1.2.sql pg_cron--1.2--1.3.sql
    pg_cron--1.3--1.4.sql pg_cron--1.4--1.4-1.sql
    pg_cron--1.4-1--1.5.sql pg_cron--1.5--1.6.sql)
set(sql "")
foreach(extension_input pg_cron.sql ${cron_upgrades})
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.6.sql "${sql}")
configure_file(pg_cron.sql pg_cron--1.0.sql COPYONLY)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.0.sql
    ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.6.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.0--1.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.1--1.2.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.2--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.3--1.4.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.4--1.4-1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.4-1--1.5.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.5--1.6.sql
    DESTINATION share/postgresql/extension/)
