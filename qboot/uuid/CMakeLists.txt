# libq_uuid：通用 UUID v4 生成与校验（无外部依赖）

add_library(q_uuid STATIC src/q_uuid.c)
target_include_directories(q_uuid PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

message(STATUS "libq_uuid enabled")
