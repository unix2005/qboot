# libq_db：统一数据库访问抽象 + 各数据库驱动

add_library(q_db STATIC
    src/db.c
)

target_include_directories(q_db PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(q_db PUBLIC q_core q_log Threads::Threads)

# ---- 内存假驱动：无真实数据库时的自测 / 演示用，无外部依赖，始终构建 ----

add_library(q_db_mock STATIC driver/mock/q_db_mock.c)
target_link_libraries(q_db_mock PUBLIC q_db)

message(STATUS "libq_db_mock enabled (in-memory fake driver)")

# ---- Oracle 驱动（ODPI-C）----

find_path(ODPI_INCLUDE NAMES dpi.h
    PATH_SUFFIXES odpi odpi-c include
    HINTS /usr/local/opt/odpi/include
          /opt/homebrew/opt/odpi/include
          /usr/local/include
          $ENV{ODPI_ROOT}/include
          $ENV{ODPI_ROOT})

find_library(ODPI_LIB NAMES odpic odpi
    PATH_SUFFIXES lib lib64
    HINTS /usr/local/opt/odpi/lib
          /opt/homebrew/opt/odpi/lib
          /usr/local/lib
          $ENV{ODPI_ROOT}/lib
          $ENV{ODPI_ROOT})

if(NOT ODPI_INCLUDE OR NOT ODPI_LIB)
    message(STATUS "ODPI-C not found -> skip libq_db_oracle (set ODPI_ROOT or install odpi)")
else()
    add_library(q_db_oracle STATIC driver/oracle/q_db_oracle.c)
    target_include_directories(q_db_oracle PRIVATE
        ${ODPI_INCLUDE}
        ${CMAKE_CURRENT_SOURCE_DIR}/driver/oracle)
    target_link_libraries(q_db_oracle PUBLIC q_db ${ODPI_LIB})
    message(STATUS "libq_db_oracle enabled, odpi=${ODPI_LIB}")
endif()

# ---- 达梦驱动（DM DPI）----

find_path(DMDPI_INCLUDE NAMES DPI.h
    PATH_SUFFIXES include
    HINTS $ENV{DM_HOME}/include
          $ENV{DM_HOME}
          /usr/local/dmdbms/include
          /opt/dmdbms/include)

find_library(DMDPI_LIB NAMES dmdpi
    PATH_SUFFIXES bin lib lib64
    HINTS $ENV{DM_HOME}/bin
          $ENV{DM_HOME}/lib
          $ENV{DM_HOME}
          /usr/local/dmdbms/bin
          /opt/dmdbms/bin)

if(NOT DMDPI_INCLUDE OR NOT DMDPI_LIB)
    message(STATUS "DM DPI not found -> skip libq_db_dameng (set DM_HOME)")
else()
    add_library(q_db_dameng STATIC driver/dameng/q_db_dameng.c)
    target_compile_definitions(q_db_dameng PRIVATE DM64)
    target_include_directories(q_db_dameng PRIVATE
        ${DMDPI_INCLUDE}
        ${CMAKE_CURRENT_SOURCE_DIR}/driver/dameng)
    target_link_libraries(q_db_dameng PUBLIC q_db ${DMDPI_LIB})
    message(STATUS "libq_db_dameng enabled, dmdpi=${DMDPI_LIB}")
endif()

# ---- MySQL 驱动（MariaDB Connector/C）----

find_path(MARIA_INCLUDE NAMES mysql.h
    PATH_SUFFIXES mariadb mysql
    HINTS /usr/local/opt/mariadb-connector-c/include
          /opt/homebrew/opt/mariadb-connector-c/include
          /usr/local/include
          $ENV{MARIA_ROOT}/include)

find_library(MARIA_LIB NAMES mariadb mysqlclient
    HINTS /usr/local/opt/mariadb-connector-c/lib
          /opt/homebrew/opt/mariadb-connector-c/lib
          /usr/local/lib
          $ENV{MARIA_ROOT}/lib)

if(NOT MARIA_INCLUDE OR NOT MARIA_LIB)
    message(STATUS "mariadb connector not found -> skip libq_db_mysql (brew install mariadb-connector-c)")
else()
    add_library(q_db_mysql STATIC driver/mysql/q_db_mysql.c)
    target_include_directories(q_db_mysql PRIVATE ${MARIA_INCLUDE})
    target_link_libraries(q_db_mysql PUBLIC q_db ${MARIA_LIB})
    message(STATUS "libq_db_mysql enabled, mariadb=${MARIA_LIB}")
endif()
