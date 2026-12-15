set(TGT_pg_visibility_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_visibility.c)
set(TGT_pg_visibility_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_pg_visibility_SRC} PROPERTIES LANGUAGE CXX)
set(pg_visibility_DEFINITIONS ${MACRO_OPTIONS})
set(pg_visibility_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_visibility TGT_pg_visibility_SRC TGT_pg_visibility_INC
    "${pg_visibility_DEFINITIONS}" "${pg_visibility_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_visibility PROPERTIES PREFIX "")
install(TARGETS pg_visibility DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_visibility.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_visibility--1.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_visibility--1.1--1.2.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_visibility--1.0--1.1.sql
    DESTINATION share/postgresql/extension/)

set(sql "")
foreach(extension_input pg_visibility--1.1.sql pg_visibility--1.1--1.2.sql)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pg_visibility--1.2.sql "${sql}")
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pg_visibility--1.2.sql
    DESTINATION share/postgresql/extension/)
