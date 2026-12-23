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
    project(pg_hashids LANGUAGES CXX)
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
endif()

set(TGT_pg_hashids_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/hashids.cpp)
set(TGT_pg_hashids_INC ${CMAKE_CURRENT_SOURCE_DIR})
set(pg_hashids_DEFINITIONS ${MACRO_OPTIONS})
set(pg_hashids_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_hashids TGT_pg_hashids_SRC TGT_pg_hashids_INC
    "${pg_hashids_DEFINITIONS}" "${pg_hashids_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_hashids PROPERTIES PREFIX "")
target_link_libraries(pg_hashids PRIVATE m)
install(TARGETS pg_hashids DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.2.1--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.2--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.1--1.2.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.0--1.1.sql
    DESTINATION share/postgresql/extension/)
