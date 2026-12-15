set(TGT_tsm_system_rows_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/tsm_system_rows.c)
set(TGT_tsm_system_rows_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_tsm_system_rows_SRC} PROPERTIES LANGUAGE CXX)
set(tsm_system_rows_DEFINITIONS ${MACRO_OPTIONS} TSM_OPENGAUSS TSM_ROWS)
set(tsm_system_rows_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(tsm_system_rows TGT_tsm_system_rows_SRC TGT_tsm_system_rows_INC
    "${tsm_system_rows_DEFINITIONS}" "${tsm_system_rows_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(tsm_system_rows PROPERTIES PREFIX "")
install(TARGETS tsm_system_rows DESTINATION lib/postgresql)
set(control "")
foreach(extension_input tsm_system_rows.control)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND control "${extension_part}")
endforeach()
string(REGEX REPLACE "trusted[ \t]*=[^\n]*\n" "" control "${control}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_rows.control "${control}")
configure_file(tsm_system_rows.opengauss.sql tsm_system_rows--1.0.sql COPYONLY)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_rows.control
    ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_rows--1.0.sql
    DESTINATION share/postgresql/extension/)
