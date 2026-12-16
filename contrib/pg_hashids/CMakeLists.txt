set(TGT_pg_hashids_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/hashids.cpp)
set(TGT_pg_hashids_INC ${CMAKE_CURRENT_SOURCE_DIR})
set(pg_hashids_DEFINITIONS ${MACRO_OPTIONS})
set(pg_hashids_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(pg_hashids TGT_pg_hashids_SRC TGT_pg_hashids_INC
    "${pg_hashids_DEFINITIONS}" "${pg_hashids_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(pg_hashids PROPERTIES PREFIX "")
target_link_libraries(pg_hashids PRIVATE m)
install(TARGETS pg_hashids DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.2.1--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.2--1.3.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.1--1.2.sql
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_hashids--1.0--1.1.sql
    DESTINATION share/postgresql/extension/)
