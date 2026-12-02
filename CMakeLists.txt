cmake_minimum_required(VERSION 3.20)
project(XDuckDB LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(BUILD_UNITTESTS OFF CACHE BOOL "")
set(BUILD_SHELL OFF CACHE BOOL "")
set(BUILD_EXTENSIONS parquet CACHE STRING "")
set(DUCKDB_EXPLICIT_VERSION v2.0.0 CACHE STRING "")
add_subdirectory(third_party/duckdb EXCLUDE_FROM_ALL)

add_library(xduckdb_worker
    src/exchange/result_buffer.cpp
    src/iceberg/split.cpp
    src/iceberg/parquet_scan.cpp
    src/protocol/bigint_page.cpp
    src/protocol/task_update.cpp
    src/task/split_queue.cpp)
target_include_directories(xduckdb_worker PUBLIC src PRIVATE
    third_party/duckdb/src/include
    third_party/duckdb/third_party/yyjson/include)
target_link_libraries(xduckdb_worker PRIVATE duckdb duckdb_yyjson duckdb_zstd)

include(CTest)
if(BUILD_TESTING)
    add_executable(iceberg_split_test tests/iceberg_split_test.cpp)
    target_include_directories(iceberg_split_test PRIVATE third_party/duckdb/src/include)
    target_link_libraries(iceberg_split_test PRIVATE xduckdb_worker duckdb)
    add_test(NAME iceberg_split COMMAND iceberg_split_test)
endif()
