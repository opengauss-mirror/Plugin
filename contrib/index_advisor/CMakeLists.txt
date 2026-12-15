add_custom_target(index_advisor ALL)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/index_advisor.control
    ${CMAKE_CURRENT_SOURCE_DIR}/index_advisor--0.2.0.sql
    DESTINATION share/postgresql/extension/)
