set(TGT_pg_cron_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pg_cron.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/job_metadata.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/task_states.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/entry.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/misc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/opengauss.c)
set(TGT_pg_cron_INC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/include ${PROJECT_SRC_DIR}/include/port ${PROJECT_SRC_DIR}/common/interfaces/libpq)
set_source_files_properties(${TGT_pg_cron_SRC} PROPERTIES LANGUAGE CXX)
set(pg_cron_DEFINITIONS ${MACRO_OPTIONS} PG_CRON_OPENGAUSS)
set(pg_cron_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_cron TGT_pg_cron_SRC TGT_pg_cron_INC
    "${pg_cron_DEFINITIONS}" "${pg_cron_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_cron PROPERTIES PREFIX "")
target_link_libraries(pg_cron PRIVATE pq pthread)
install(TARGETS pg_cron DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron.control
    DESTINATION share/postgresql/extension/)

set(cron_upgrades
    pg_cron--1.0--1.1.sql pg_cron--1.1--1.2.sql pg_cron--1.2--1.3.sql
    pg_cron--1.3--1.4.sql pg_cron--1.4--1.4-1.sql
    pg_cron--1.4-1--1.5.sql pg_cron--1.5--1.6.sql)
set(sql "")
foreach(extension_input pg_cron.sql ${cron_upgrades})
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.6.sql "${sql}")
configure_file(pg_cron.sql pg_cron--1.0.sql COPYONLY)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.0.sql
    ${CMAKE_CURRENT_BINARY_DIR}/pg_cron--1.6.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.0--1.1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.1--1.2.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.2--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.3--1.4.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.4--1.4-1.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.4-1--1.5.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_cron--1.5--1.6.sql
    DESTINATION share/postgresql/extension/)
