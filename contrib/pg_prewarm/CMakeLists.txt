set(TGT_pg_prewarm_SRC ${CMAKE_CURRENT_SOURCE_DIR}/pg_prewarm.c)
set(TGT_pg_prewarm_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_pg_prewarm_SRC} PROPERTIES LANGUAGE CXX)

set(pg_prewarm_DEF_OPTIONS ${MACRO_OPTIONS} -DPREWARM_OPENGAUSS)
set(pg_prewarm_COMPILE_OPTIONS
    ${OPTIMIZE_OPTIONS}
    ${OS_OPTIONS}
    ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS}
    ${LIB_SECURE_OPTIONS}
    ${CHECK_OPTIONS}
)
set(pg_prewarm_LINK_OPTIONS ${LIB_LINK_OPTIONS})
add_shared_libtarget(pg_prewarm TGT_pg_prewarm_SRC TGT_pg_prewarm_INC
    "${pg_prewarm_DEF_OPTIONS}"
    "${pg_prewarm_COMPILE_OPTIONS}"
    "${pg_prewarm_LINK_OPTIONS}")
set_target_properties(pg_prewarm PROPERTIES PREFIX "")

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_prewarm.control
    ${CMAKE_CURRENT_SOURCE_DIR}/pg_prewarm--1.2.sql
    DESTINATION share/postgresql/extension/)
install(TARGETS pg_prewarm DESTINATION lib/postgresql)
