set(TGT_amcheck_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/verify_heapam.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/verify_nbtree.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/bloomfilter.cpp)
set(TGT_amcheck_INC ${CMAKE_CURRENT_SOURCE_DIR})
set(amcheck_DEFINITIONS ${MACRO_OPTIONS})
set(amcheck_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(amcheck TGT_amcheck_SRC TGT_amcheck_INC
    "${amcheck_DEFINITIONS}" "${amcheck_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(amcheck PROPERTIES PREFIX "")
install(TARGETS amcheck DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/amcheck.control
    ${CMAKE_CURRENT_SOURCE_DIR}/amcheck--1.4.sql
    DESTINATION share/postgresql/extension/)
