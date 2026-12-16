set(TGT_pgaudit_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/pgaudit.c)
set(TGT_pgaudit_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_pgaudit_SRC} PROPERTIES LANGUAGE CXX)
set(pgaudit_DEFINITIONS ${MACRO_OPTIONS})
set(pgaudit_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pgaudit TGT_pgaudit_SRC TGT_pgaudit_INC
    "${pgaudit_DEFINITIONS}" "${pgaudit_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pgaudit PROPERTIES PREFIX "")
install(TARGETS pgaudit DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pgaudit.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pgaudit--17.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pgaudit--17.0--17.1.sql
    DESTINATION share/postgresql/extension/)
install(FILES LICENSE DESTINATION share/postgresql/extension RENAME pgaudit.LICENSE)
