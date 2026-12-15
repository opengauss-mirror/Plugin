set(TGT_tsm_system_time_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/tsm_system_time.c)
set(TGT_tsm_system_time_INC ${CMAKE_CURRENT_SOURCE_DIR})
set_source_files_properties(${TGT_tsm_system_time_SRC} PROPERTIES LANGUAGE CXX)
set(tsm_system_time_DEFINITIONS ${MACRO_OPTIONS} TSM_OPENGAUSS TSM_TIME)
set(tsm_system_time_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(tsm_system_time TGT_tsm_system_time_SRC TGT_tsm_system_time_INC
    "${tsm_system_time_DEFINITIONS}" "${tsm_system_time_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(tsm_system_time PROPERTIES PREFIX "")
install(TARGETS tsm_system_time DESTINATION lib/postgresql)
set(control "")
foreach(extension_input tsm_system_time.control)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND control "${extension_part}")
endforeach()
string(REGEX REPLACE "trusted[ \t]*=[^\n]*\n" "" control "${control}")
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_time.control "${control}")
configure_file(tsm_system_time.opengauss.sql tsm_system_time--1.0.sql COPYONLY)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_time.control
    ${CMAKE_CURRENT_BINARY_DIR}/tsm_system_time--1.0.sql
    DESTINATION share/postgresql/extension/)
