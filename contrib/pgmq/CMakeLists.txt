configure_file(sql/pgmq.sql pgmq--1.5.1.sql COPYONLY)
add_custom_target(pgmq ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/pgmq--1.5.1.sql)
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pgmq.control
    ${CMAKE_CURRENT_BINARY_DIR}/pgmq--1.5.1.sql
    DESTINATION share/postgresql/extension/)
