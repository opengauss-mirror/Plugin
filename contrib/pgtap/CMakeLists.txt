set(sql "")
foreach(extension_input sql/pgtap.sql.in)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
string(REPLACE "__OS__" "linux" sql "${sql}")
string(REPLACE "__VERSION__" "1.2" sql "${sql}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pgtap--1.2.0.sql "${sql}")
add_custom_target(pgtap ALL)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pgtap.control
    ${CMAKE_CURRENT_BINARY_DIR}/pgtap--1.2.0.sql
    DESTINATION share/postgresql/extension/)
