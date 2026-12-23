# Build the native C++ module and client with the kernel toolchain.
# Standalone builds run in this directory and locate the CMake-built kernel
# source tree through CODE_BASE (set by the openGauss build environment).
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.16.5)
    if(DEFINED ENV{CODE_BASE})
        set(PROJECT_OPENGS_DIR "$ENV{CODE_BASE}")
    else()
        set(PROJECT_OPENGS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../..")
    endif()
    load_cache("${PROJECT_OPENGS_DIR}/tmp_build" READ_WITH_PREFIX "" CMAKE_CXX_COMPILER CMAKE_INSTALL_PREFIX USE_SSL ENABLE_OPENSSL3 ENABLE_LITE_MODE)
    execute_process(COMMAND "${CMAKE_INSTALL_PREFIX}/bin/pg_config" --cflags
        OUTPUT_VARIABLE server_flags RESULT_VARIABLE status)
    if(NOT status EQUAL 0 OR NOT DEFINED ENV{THIRD_BIN_PATH})
        message(FATAL_ERROR "Build and install openGauss with CMake first and set THIRD_BIN_PATH")
    endif()
    set(CMAKE_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}" CACHE PATH "Install prefix")
    project(pg_repack LANGUAGES CXX)
    separate_arguments(OPTIMIZE_OPTIONS UNIX_COMMAND "${server_flags}")
    list(REMOVE_ITEM OPTIMIZE_OPTIONS -fPIE -fpie)
    set(LIB_SECURE_OPTIONS -Wno-builtin-macro-redefined)
    set(LIB_LINK_OPTIONS -pthread -Wl,-z,noexecstack -Wl,-z,relro,-z,now)
    set(BIN_SECURE_OPTIONS -fPIE -fno-common -fstack-protector)
    set(BIN_LINK_OPTIONS -pthread -std=c++14 -fPIE -pie -Wl,-z,noexecstack -Wl,-z,relro,-z,now)
    set(CMAKE_SKIP_RPATH TRUE)
    set(MACRO_OPTIONS $<$<BOOL:${ENABLE_OPENSSL3}>:ENABLE_OPENSSL3>)
    set(BUILD_TUPLE "${CMAKE_SYSTEM_PROCESSOR}")
    include("${PROJECT_OPENGS_DIR}/cmake/src/build_function.cmake")
    include("${PROJECT_OPENGS_DIR}/cmake/src/set_thirdparty_path.cmake")
    set(PROJECT_INCLUDE_DIR "${PROJECT_OPENGS_DIR}/tmp_build" "${PROJECT_OPENGS_DIR}/src/include"
        ${KERBEROS_INCLUDE_PATH} ${LIBOPENSSL_INCLUDE_PATH} ${ZLIB_INCLUDE_PATH} ${CJSON_INCLUDE_PATH})
    set(PROJECT_SRC_DIR "${PROJECT_OPENGS_DIR}/src")
    # pq and pgport_static are in-tree kernel targets; standalone links the
    # kernel build outputs instead (pgport_static is installed as libpgport.a).
    link_directories("${PROJECT_OPENGS_DIR}/tmp_build/lib")
    add_library(pgport_static STATIC IMPORTED)
    set_target_properties(pgport_static PROPERTIES
        IMPORTED_LOCATION "${PROJECT_OPENGS_DIR}/tmp_build/lib/libpgport.a")
endif()

set(TGT_pg_repack_lib_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/repack.c
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/pgut/pgut-spi.c)
set(TGT_pg_repack_lib_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_pg_repack_lib_SRC} PROPERTIES LANGUAGE CXX)
set(pg_repack_lib_DEFINITIONS ${MACRO_OPTIONS} REPACK_OPENGAUSS REPACK_VERSION=1.5.2)
set(pg_repack_lib_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_repack_lib TGT_pg_repack_lib_SRC TGT_pg_repack_lib_INC
    "${pg_repack_lib_DEFINITIONS}" "${pg_repack_lib_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_repack_lib PROPERTIES PREFIX "")
set_target_properties(pg_repack_lib PROPERTIES OUTPUT_NAME pg_repack)
install(TARGETS pg_repack_lib DESTINATION lib/postgresql)
set(repack_client_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/bin/pg_repack.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bin/pgut/pgut.c
    ${CMAKE_CURRENT_SOURCE_DIR}/bin/pgut/pgut-fe.c)
set_source_files_properties(${repack_client_sources} PROPERTIES LANGUAGE CXX)
set(repack_client_includes ${CMAKE_CURRENT_SOURCE_DIR}
    ${PROJECT_SRC_DIR}/common/interfaces/libpq ${PROJECT_SRC_DIR}/include/libpq)
set(repack_client_definitions ${MACRO_OPTIONS} -DFRONTEND -DREPACK_OPENGAUSS -DREPACK_VERSION=1.5.2)
set(repack_client_options ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${BIN_SECURE_OPTIONS} ${CHECK_OPTIONS})
# Match the kernel clients: libpq's private dependencies must also be
# available when linking the executable, without relying on LD_LIBRARY_PATH.
set(repack_client_libraries pq pgport_static securec crypt pthread dl ssl crypto)
if(NOT "${ENABLE_LITE_MODE}" STREQUAL "ON")
    list(APPEND repack_client_libraries gssapi_krb5_gauss gssrpc_gauss
        krb5_gauss krb5support_gauss k5crypto_gauss com_err_gauss)
endif()
add_bintarget(pg_repack repack_client_sources repack_client_includes
    "${repack_client_definitions}" "${repack_client_options}" "${BIN_LINK_OPTIONS}"
    "${repack_client_libraries}")
target_link_directories(pg_repack PRIVATE ${SECURE_LIB_PATH}
    ${LIBOPENSSL_LIB_PATH} ${KERBEROS_LIB_PATH})
install(TARGETS pg_repack RUNTIME DESTINATION bin)
set(control "")
foreach(extension_input lib/pg_repack.control.in)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND control "${extension_part}")
endforeach()
string(REPLACE "REPACK_VERSION" "1.5.2" control "${control}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pg_repack.control "${control}")
set(sql "")
foreach(extension_input lib/pg_repack.sql.in)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
string(REPLACE "REPACK_VERSION" "1.5.2" sql "${sql}")
set(compat "")
foreach(extension_input lib/opengauss.sql)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND compat "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pg_repack--1.5.2.sql "${sql}${compat}")
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pg_repack.control
    ${CMAKE_CURRENT_BINARY_DIR}/pg_repack--1.5.2.sql
    DESTINATION share/postgresql/extension/)
