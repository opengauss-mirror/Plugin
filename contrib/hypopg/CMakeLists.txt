set(TGT_hypopg_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/hypopg.c
    ${CMAKE_CURRENT_SOURCE_DIR}/hypopg_index.c
    ${CMAKE_CURRENT_SOURCE_DIR}/import/hypopg_import.c
    ${CMAKE_CURRENT_SOURCE_DIR}/import/hypopg_import_index.c)
set(TGT_hypopg_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_hypopg_SRC} PROPERTIES LANGUAGE CXX)
set(hypopg_DEFINITIONS ${MACRO_OPTIONS} HYPOPG_OPENGAUSS)
set(hypopg_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(hypopg TGT_hypopg_SRC TGT_hypopg_INC
    "${hypopg_DEFINITIONS}" "${hypopg_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(hypopg PROPERTIES PREFIX "")
install(TARGETS hypopg DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/hypopg.control
    ${CMAKE_CURRENT_SOURCE_DIR}/hypopg--1.4.1.sql
    DESTINATION share/postgresql/extension/)
