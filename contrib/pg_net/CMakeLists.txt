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
    project(pg_net LANGUAGES CXX)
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

# Reuse the same libcurl headers and shared library as the kernel.
set(TGT_pg_net_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/errors.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/event.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/util.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/worker.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/opengauss.c)
set(TGT_pg_net_INC ${CMAKE_CURRENT_SOURCE_DIR} ${LIBCURL_INCLUDE_PATH})
set_source_files_properties(${TGT_pg_net_SRC} PROPERTIES LANGUAGE CXX)
set(pg_net_DEFINITIONS ${MACRO_OPTIONS})
set(pg_net_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_net TGT_pg_net_SRC TGT_pg_net_INC
    "${pg_net_DEFINITIONS}" "${pg_net_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_net PROPERTIES PREFIX "")
target_link_libraries(pg_net PRIVATE curl pthread)
install(TARGETS pg_net DESTINATION lib/postgresql)
target_compile_definitions(pg_net PRIVATE EXTVERSION="0.19.5")
target_link_directories(pg_net PRIVATE ${LIBCURL_LIB_PATH})
set(EXTVERSION 0.19.5)
configure_file(pg_net.control.in pg_net.control @ONLY)
configure_file(sql/pg_net.sql pg_net--0.19.5.sql COPYONLY)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pg_net.control
    ${CMAKE_CURRENT_BINARY_DIR}/pg_net--0.19.5.sql
    DESTINATION share/postgresql/extension/)

file(GLOB net_upgrades CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/sql/pg_net--*--*.sql")
install(FILES ${net_upgrades} DESTINATION share/postgresql/extension)
install(FILES LICENSE DESTINATION share/postgresql/extension RENAME pg_net.LICENSE)
