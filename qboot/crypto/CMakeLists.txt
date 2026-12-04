# libq_crypto：通用加解密（当前为 AES-256-GCM 密码密文）

find_path(CRYPTO_INCLUDE NAMES openssl/evp.h
    PATH_SUFFIXES openssl include
    HINTS /usr/local/include /usr/local/opt/openssl/include)

find_library(CRYPTO_LIB NAMES crypto
    PATH_SUFFIXES lib lib64
    HINTS /usr/local/lib /usr/local/opt/openssl/lib)

if(NOT CRYPTO_INCLUDE OR NOT CRYPTO_LIB)
    message(FATAL_ERROR
        "libcrypto not found. install libssl-dev / openssl-devel, or set CRYPTO_INCLUDE and CRYPTO_LIB.")
endif()

add_library(q_crypto STATIC src/q_crypto.c)
target_include_directories(q_crypto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(q_crypto PRIVATE ${CRYPTO_INCLUDE})
target_link_libraries(q_crypto PUBLIC ${CRYPTO_LIB})

message(STATUS "libq_crypto enabled, libcrypto=${CRYPTO_LIB}")
