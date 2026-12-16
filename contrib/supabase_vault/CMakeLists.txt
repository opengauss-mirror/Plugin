set(SODIUM_ROOT "$ENV{SODIUM_ROOT}" CACHE PATH "libsodium installation prefix (static PIC library)")
find_path(SODIUM_INCLUDE_DIR sodium.h HINTS ${SODIUM_ROOT}/include)
find_library(SODIUM_LIBRARY NAMES libsodium.a HINTS ${SODIUM_ROOT}/lib ${SODIUM_ROOT}/lib64)
if(NOT SODIUM_INCLUDE_DIR OR NOT SODIUM_LIBRARY)
    message(FATAL_ERROR "supabase_vault requires libsodium development files; set SODIUM_ROOT")
endif()
set(TGT_supabase_vault_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/supabase_vault.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/pgsodium.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/crypto_aead_det_xchacha20.c)
set(TGT_supabase_vault_INC ${CMAKE_CURRENT_SOURCE_DIR} ${SODIUM_INCLUDE_DIR})
set_source_files_properties(${TGT_supabase_vault_SRC} PROPERTIES LANGUAGE CXX)
set(supabase_vault_DEFINITIONS ${MACRO_OPTIONS} VAULT_OPENGAUSS)
set(supabase_vault_OPTIONS ${OPTIMIZE_OPTIONS} ${OS_OPTIONS} ${PROTECT_OPTIONS}
    ${WARNING_OPTIONS} ${LIB_SECURE_OPTIONS} ${CHECK_OPTIONS})
add_shared_libtarget(supabase_vault TGT_supabase_vault_SRC TGT_supabase_vault_INC
    "${supabase_vault_DEFINITIONS}" "${supabase_vault_OPTIONS}" "${LIB_LINK_OPTIONS}")
set_target_properties(supabase_vault PROPERTIES PREFIX "")
target_link_libraries(supabase_vault PRIVATE ${SODIUM_LIBRARY} pthread)
install(TARGETS supabase_vault DESTINATION lib/postgresql)
set(VAULT_VERSION 0.3.1)
configure_file(supabase_vault.control.in supabase_vault.control @ONLY)
set(sql "")
foreach(extension_input sql/supabase_vault--0.3.0.sql sql/supabase_vault--0.3.0--0.3.1.sql)
    get_filename_component(extension_input "${extension_input}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_input}")
    file(READ "${extension_input}" extension_part)
    string(APPEND sql "${extension_part}")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/supabase_vault--0.3.1.sql "${sql}")
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/supabase_vault.control
    ${CMAKE_CURRENT_BINARY_DIR}/supabase_vault--0.3.1.sql
    DESTINATION share/postgresql/extension/)

install(FILES LICENSE DESTINATION share/postgresql/extension RENAME supabase_vault.LICENSE)
install(FILES LICENSE.libsodium DESTINATION share/postgresql/extension RENAME supabase_vault.libsodium.LICENSE)
