cmake_minimum_required(VERSION 3.20)
project(org_tree_service VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_C_FLAGS_RELEASE "-O2 -g -DNDEBUG")
add_compile_options(-Wall -Wextra -Wshadow -Wno-unused-parameter)

find_package(qboot CONFIG REQUIRED)

foreach(t q_http q_mapper q_db_oracle q_db q_crypto q_reg q_httpc q_conf q_log q_core)
    if(NOT TARGET qboot::${t})
        message(FATAL_ERROR
            "qboot::${t} 不存在。请确认 qboot 构建时启用了 ODPI-C 并已安装。")
    endif()
endforeach()

find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(JANSSON QUIET IMPORTED_TARGET jansson)
endif()

add_executable(org_tree_service src/org_tree_service.c)
target_compile_definitions(org_tree_service PRIVATE Q_HAVE_ORACLE=1)
target_link_libraries(org_tree_service PRIVATE
    qboot::q_http
    qboot::q_mapper
    qboot::q_db_oracle
    qboot::q_db
    qboot::q_crypto
    qboot::q_reg
    qboot::q_httpc
    qboot::q_conf
    qboot::q_log
    qboot::q_core)

if(TARGET PkgConfig::JANSSON)
    target_link_libraries(org_tree_service PRIVATE PkgConfig::JANSSON)
endif()

include(GNUInstallDirs)
install(TARGETS org_tree_service RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY conf/ DESTINATION ${CMAKE_INSTALL_DATADIR}/org_tree_service/conf)
install(DIRECTORY mapper/ DESTINATION ${CMAKE_INSTALL_DATADIR}/org_tree_service/mapper)
install(DIRECTORY scripts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/org_tree_service/scripts
        FILES_MATCHING PATTERN "*.sh")
