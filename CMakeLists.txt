cmake_minimum_required(VERSION 3.10)
project(kv_rpc CXX)

# ============================================================================
# kv_rpc:自研 RPC 框架 × 自研 LSM-Tree KV 引擎 联动服务
#
# 两个依赖以 git submodule 放在 third_party/ 下,本仓库不复制它们的源码:
#   third_party/rpc_framework  → https://github.com/FSSLI/rpc_framework
#   third_party/kv_engine      → https://github.com/FSSLI/kv_engine
# 首次克隆:git clone --recursive ...(或 git submodule update --init --recursive)
# 布局不一致时用 -DKV_ENGINE_DIR=... -DRPC_FRAMEWORK_DIR=... 覆盖。
# ============================================================================

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 默认 Debug:测试必须 Debug 构建跑
# (Release 的 -DNDEBUG 会把 assert 全部禁掉,测试假绿——踩过的坑)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug)
endif()
set(CMAKE_CXX_FLAGS_DEBUG "-g -O0")
set(CMAKE_CXX_FLAGS_RELEASE "-O2 -DNDEBUG")

set(KV_ENGINE_DIR     "${CMAKE_CURRENT_SOURCE_DIR}/third_party/kv_engine"     CACHE PATH "KV 引擎源码目录")
set(RPC_FRAMEWORK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rpc_framework" CACHE PATH "RPC 框架源码目录")

if(NOT EXISTS "${KV_ENGINE_DIR}/include/kv_db.h")
    message(FATAL_ERROR
        "找不到 KV 引擎:${KV_ENGINE_DIR}\n"
        "先 git submodule update --init --recursive,或用 -DKV_ENGINE_DIR=<路径> 指定")
endif()
if(NOT EXISTS "${RPC_FRAMEWORK_DIR}/src/server/rpc_server.h")
    message(FATAL_ERROR
        "找不到 RPC 框架:${RPC_FRAMEWORK_DIR}\n"
        "先 git submodule update --init --recursive,或用 -DRPC_FRAMEWORK_DIR=<路径> 指定")
endif()

find_package(Threads REQUIRED)
find_package(Protobuf REQUIRED)   # 需要 protobuf-compiler + libprotobuf-dev

# ---- 1. KV 引擎静态库(引用 submodule 源码,不拷贝) ----
set(KV_SOURCES
    ${KV_ENGINE_DIR}/src/kv_db.cc
    ${KV_ENGINE_DIR}/src/memtable.cc
    ${KV_ENGINE_DIR}/src/write_batch.cc
    ${KV_ENGINE_DIR}/src/wal.cc
    ${KV_ENGINE_DIR}/src/sstable.cc
    ${KV_ENGINE_DIR}/src/version_set.cc
    ${KV_ENGINE_DIR}/src/merging_iterator.cc
    ${KV_ENGINE_DIR}/src/lru_cache.cc
    ${KV_ENGINE_DIR}/src/bloom_filter.cc
)
add_library(kv_engine STATIC ${KV_SOURCES})
target_include_directories(kv_engine PUBLIC ${KV_ENGINE_DIR}/include)
target_link_libraries(kv_engine PUBLIC Threads::Threads)

# ---- 2. kv_service.proto 构建时现场生成 ----
# 不把 .pb.cc 提交进仓库:生成物会跟本机 protoc 版本漂移(docker 部署踩过),
# 现场生成永远与本机 libprotobuf 一致。
set(KV_PROTO ${CMAKE_CURRENT_SOURCE_DIR}/proto/kv_service.proto)
set(KV_PROTO_SRCS ${CMAKE_CURRENT_BINARY_DIR}/kv_service.pb.cc)
set(KV_PROTO_HDRS ${CMAKE_CURRENT_BINARY_DIR}/kv_service.pb.h)
add_custom_command(
    OUTPUT ${KV_PROTO_SRCS} ${KV_PROTO_HDRS}
    COMMAND ${Protobuf_PROTOC_EXECUTABLE}
            --cpp_out=${CMAKE_CURRENT_BINARY_DIR}
            --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto
            ${KV_PROTO}
    DEPENDS ${KV_PROTO}
    COMMENT "protoc: kv_service.proto -> kv_service.pb.{h,cc}")
add_library(kv_proto STATIC ${KV_PROTO_SRCS})
target_include_directories(kv_proto PUBLIC ${CMAKE_CURRENT_BINARY_DIR} ${Protobuf_INCLUDE_DIRS})
target_link_libraries(kv_proto PUBLIC ${Protobuf_LIBRARIES})

# ---- 3. RPC 框架(整个工程作子目录;EXCLUDE_FROM_ALL → 只编链到的 network 库) ----
# 框架源码以 src/ 为 include 根(#include "server/rpc_server.h")。
# 它自己的 CMakeLists 用的是 ${CMAKE_SOURCE_DIR},被当作子目录时会指到本仓库,
# 所以在这里提前注入正确的 include 根(目录属性,子目录会继承)。
include_directories(${RPC_FRAMEWORK_DIR}/src ${RPC_FRAMEWORK_DIR})
add_subdirectory(${RPC_FRAMEWORK_DIR} ${CMAKE_CURRENT_BINARY_DIR}/rpc_framework EXCLUDE_FROM_ALL)

# ---- 4. 本仓库的可执行 ----
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)  # kv_service.h

add_executable(kv_server kv_server_main.cc src/kv_service.cc)
target_link_libraries(kv_server PRIVATE kv_engine kv_proto network)

add_executable(kv_client client/kv_client_cli.cc)
target_link_libraries(kv_client PRIVATE kv_proto network)

add_executable(bench_kv_client bench/bench_kv_client.cc)
target_link_libraries(bench_kv_client PRIVATE kv_proto network)

enable_testing()
add_executable(test_kv_rpc_e2e tests/test_kv_rpc_e2e.cc src/kv_service.cc)
target_link_libraries(test_kv_rpc_e2e PRIVATE kv_engine kv_proto network)
add_test(NAME kv_rpc_e2e COMMAND test_kv_rpc_e2e)
