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
