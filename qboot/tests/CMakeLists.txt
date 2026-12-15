add_executable(test_core test_core.c)
target_link_libraries(test_core PRIVATE q_core)

add_executable(test_log test_log.c)
target_link_libraries(test_log PRIVATE q_log q_core)

add_executable(test_conf test_conf.c)
target_link_libraries(test_conf PRIVATE q_conf q_core)

add_executable(test_crypto test_crypto.c)
target_link_libraries(test_crypto PRIVATE q_crypto)

add_executable(test_uuid test_uuid.c)
target_link_libraries(test_uuid PRIVATE q_uuid)

if(TARGET q_reg AND TARGET q_http)
    add_executable(test_reg test_reg.c)
    target_link_libraries(test_reg PRIVATE q_reg q_httpc q_http q_core q_log)
endif()

if(TARGET q_mapper)
    add_executable(test_mapper test_mapper.c)
    target_link_libraries(test_mapper PRIVATE q_mapper q_db_mock q_db q_log q_core)
    target_compile_definitions(test_mapper PRIVATE
        Q_DEFAULT_XML="${CMAKE_CURRENT_SOURCE_DIR}/mapper/User.xml")
endif()

if(TARGET q_db_oracle)
    add_executable(test_db_oracle test_db_oracle.c)
    target_include_directories(test_db_oracle PRIVATE ${CMAKE_SOURCE_DIR}/db/driver/oracle)
    target_link_libraries(test_db_oracle PRIVATE q_db_oracle q_db q_log q_core)
endif()

if(TARGET q_db_dameng)
    add_executable(test_db_dameng test_db_dameng.c)
    target_include_directories(test_db_dameng PRIVATE ${CMAKE_SOURCE_DIR}/db/driver/dameng)
    target_link_libraries(test_db_dameng PRIVATE q_db_dameng q_db q_log q_core)
endif()
