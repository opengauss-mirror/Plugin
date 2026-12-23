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
    project(address_standardizer LANGUAGES CXX)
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

find_path(PCRE2_INCLUDE_DIR pcre2.h REQUIRED)
find_library(PCRE2_LIBRARY pcre2-8 REQUIRED)
set(TGT_address_standardizer_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/address_parser.c
    ${CMAKE_CURRENT_SOURCE_DIR}/address_standardizer.c
    ${CMAKE_CURRENT_SOURCE_DIR}/std_pg_hash.c
    ${CMAKE_CURRENT_SOURCE_DIR}/analyze.c
    ${CMAKE_CURRENT_SOURCE_DIR}/err_param.c
    ${CMAKE_CURRENT_SOURCE_DIR}/export.c
    ${CMAKE_CURRENT_SOURCE_DIR}/gamma.c
    ${CMAKE_CURRENT_SOURCE_DIR}/hash.c
    ${CMAKE_CURRENT_SOURCE_DIR}/lexicon.c
    ${CMAKE_CURRENT_SOURCE_DIR}/pagc_tools.c
    ${CMAKE_CURRENT_SOURCE_DIR}/parseaddress-api.c
    ${CMAKE_CURRENT_SOURCE_DIR}/standard.c
    ${CMAKE_CURRENT_SOURCE_DIR}/tokenize.c)
set(TGT_address_standardizer_INC ${CMAKE_CURRENT_SOURCE_DIR} ${PCRE2_INCLUDE_DIR})
set_source_files_properties(${TGT_address_standardizer_SRC} PROPERTIES LANGUAGE CXX)
set(address_standardizer_DEFINITIONS ${MACRO_OPTIONS} PCRE_VERSION=2)
set(address_standardizer_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(address_standardizer TGT_address_standardizer_SRC TGT_address_standardizer_INC
    "${address_standardizer_DEFINITIONS}" "${address_standardizer_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(address_standardizer PROPERTIES PREFIX "")
set_target_properties(address_standardizer PROPERTIES OUTPUT_NAME address_standardizer-3)
target_link_libraries(address_standardizer PRIVATE ${PCRE2_LIBRARY})
install(TARGETS address_standardizer DESTINATION lib/postgresql)
set(EXTVERSION 3.3.7)
configure_file(address_standardizer.control.in address_standardizer.control @ONLY)
configure_file(address_standardizer_data_us.control.in address_standardizer_data_us.control @ONLY)
set(sql "")
foreach(extension_input address_standardizer_types.sql.in address_standardizer_functions.sql.in)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
string(REPLACE "CREATE OR REPLACE FUNCTION" "CREATE FUNCTION" sql "${sql}")
string(REPLACE "MODULE_PATHNAME" "$libdir/address_standardizer-3" sql "${sql}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer--3.3.7.sql "${sql}")
set(sql "")
foreach(extension_input us_lex.sql us_gaz.sql us_rules.sql sql_bits/address_standardizer_data_us_mark_editable_objects.sql.in)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer_data_us--3.3.7.sql "${sql}")
add_custom_target(address_standardizer_data_us ALL)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer.control
    ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer_data_us.control
    ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer--3.3.7.sql
    ${CMAKE_CURRENT_BINARY_DIR}/address_standardizer_data_us--3.3.7.sql
    DESTINATION share/postgresql/extension/)

install(FILES COPYING DESTINATION share/postgresql/extension RENAME address_standardizer.COPYING)
