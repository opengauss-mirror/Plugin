add_custom_target(pgjwt ALL)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pgjwt.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pgjwt--0.1.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pgjwt--0.1.0--0.1.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pgjwt--0.1.1--0.2.0.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pgjwt--0.2.0.sql
    DESTINATION share/postgresql/extension/)
