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
