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
    project(http LANGUAGES CXX)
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

set(TGT_http_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/http.c)
set(TGT_http_INC ${CMAKE_CURRENT_SOURCE_DIR} ${LIBCURL_INCLUDE_PATH})
set_source_files_properties(${TGT_http_SRC} PROPERTIES LANGUAGE CXX)
set(http_DEFINITIONS ${MACRO_OPTIONS})
set(http_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(http TGT_http_SRC TGT_http_INC
    "${http_DEFINITIONS}" "${http_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(http PROPERTIES PREFIX "")
target_link_libraries(http PRIVATE curl pthread)
install(TARGETS http DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/http.control
    DESTINATION share/postgresql/extension/)

target_link_directories(http PRIVATE ${LIBCURL_LIB_PATH})
file(GLOB http_sql CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/http--*.sql")
install(FILES ${http_sql} DESTINATION share/postgresql/extension)
