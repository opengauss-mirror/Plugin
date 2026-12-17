set(TGT_http_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/http.c)
set(TGT_http_INC ${CMAKE_CURRENT_SOURCE_DIR} ${LIBCURL_INCLUDE_PATH})
set_source_files_properties(${TGT_http_SRC} PROPERTIES LANGUAGE CXX)
set(http_DEFINITIONS ${MACRO_OPTIONS})
set(http_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(http TGT_http_SRC TGT_http_INC
    "${http_DEFINITIONS}" "${http_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(http PROPERTIES PREFIX "")
target_link_libraries(http PRIVATE curl pthread)
install(TARGETS http DESTINATION lib/postgresql)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/http.control
    DESTINATION share/postgresql/extension/)

target_link_directories(http PRIVATE ${LIBCURL_LIB_PATH})
file(GLOB http_sql CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/http--*.sql")
install(FILES ${http_sql} DESTINATION share/postgresql/extension)
