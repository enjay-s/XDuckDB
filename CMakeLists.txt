cmake_minimum_required(VERSION 3.20)
project(XDuckDB LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(BUILD_UNITTESTS OFF CACHE BOOL "")
set(BUILD_SHELL OFF CACHE BOOL "")
set(BUILD_EXTENSIONS parquet CACHE STRING "")
set(DUCKDB_EXPLICIT_VERSION v2.0.0 CACHE STRING "")
add_subdirectory(third_party/duckdb EXCLUDE_FROM_ALL)
include(cmake/DuckDBBufferAllocator.cmake)
xduckdb_patch_duckdb_buffer_allocator()

add_library(xduckdb_worker
    src/engine/decimal.cpp
    src/engine/duckdb_error.cpp
    src/engine/duckdb_memory.cpp
    src/engine/query_memory.cpp
    src/engine/expression_evaluator.cpp
    src/engine/query_pipeline.cpp
    src/engine/remote_page_stream.cpp
    src/engine/temporary_table.cpp
    src/exchange/broadcast_buffer.cpp
    src/exchange/bigint_partition.cpp
    src/exchange/result_buffer.cpp
    src/iceberg/split.cpp
    src/iceberg/parquet_scan.cpp
    src/plan/expression/parser.cpp
    src/plan/fragment.cpp
    src/plan/function/aggregate.cpp
    src/plan/function/scalar.cpp
    src/plan/node/aggregation.cpp
    src/plan/node/join.cpp
    src/plan/node/ordering.cpp
    src/plan/node/scan.cpp
    src/plan/node/window.cpp
    src/plan/operator/binary.cpp
    src/plan/symbols.cpp
    src/plan/type/mapping.cpp
    src/protocol/bigint_page.cpp
    src/protocol/task_update.cpp
    src/task/bigint_join.cpp
    src/task/decimal_sum.cpp
    src/task/final_aggregation_pipeline.cpp
    src/task/grouped_aggregation.cpp
    src/task/ordered_projection.cpp
    src/task/scan_aggregation_pipeline.cpp
    src/task/scan_task.cpp
    src/task/split_queue.cpp)
target_include_directories(xduckdb_worker PUBLIC src PRIVATE
    third_party/duckdb/src/include
    third_party/duckdb/third_party/yyjson/include)
target_link_libraries(xduckdb_worker PRIVATE duckdb duckdb_yyjson duckdb_zstd)

find_package(Threads REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto SSL)
target_link_libraries(xduckdb_worker PRIVATE OpenSSL::Crypto)
add_library(xduckdb_local_http
    src/exchange/direct_exchange_client.cpp
    src/server/local_worker.cpp
    src/server/trino_node.cpp
    src/task/executor.cpp)
target_include_directories(xduckdb_local_http PRIVATE
    third_party/duckdb/src/include
    third_party/duckdb/third_party/httplib
    third_party/duckdb/third_party/yyjson/include)
target_compile_definitions(xduckdb_local_http PRIVATE CPPHTTPLIB_OPENSSL_SUPPORT)
target_link_libraries(xduckdb_local_http PUBLIC xduckdb_worker PRIVATE duckdb duckdb_yyjson Threads::Threads OpenSSL::SSL OpenSSL::Crypto)

add_executable(xduckdb-local-worker src/server/main.cpp)
target_include_directories(xduckdb-local-worker PRIVATE third_party/duckdb/src/include)
target_link_libraries(xduckdb-local-worker PRIVATE xduckdb_local_http duckdb)

include(CTest)
if(BUILD_TESTING)
    add_executable(executor_wakeup_test tests/executor_wakeup_test.cpp)
    target_link_libraries(executor_wakeup_test PRIVATE xduckdb_local_http Threads::Threads)
    add_test(NAME executor_wakeup COMMAND executor_wakeup_test)
    set_tests_properties(executor_wakeup PROPERTIES TIMEOUT 15)
    add_executable(iceberg_split_test tests/iceberg_split_test.cpp)
    target_include_directories(iceberg_split_test PRIVATE third_party/duckdb/src/include)
    target_link_libraries(iceberg_split_test PRIVATE xduckdb_worker duckdb)
    add_test(NAME iceberg_split COMMAND iceberg_split_test)
    add_executable(q21_fragment_contract_test tests/q21_fragment_contract_test.cpp)
    target_include_directories(q21_fragment_contract_test PRIVATE third_party/duckdb/src/include)
    target_compile_definitions(q21_fragment_contract_test PRIVATE
        XDuckDB_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    target_link_libraries(q21_fragment_contract_test PRIVATE xduckdb_worker duckdb)
    add_test(NAME q21_fragment_contract COMMAND q21_fragment_contract_test)
    add_executable(duckdb_buffer_allocator_test tests/duckdb_buffer_allocator_test.cpp)
    target_include_directories(duckdb_buffer_allocator_test PRIVATE third_party/duckdb/src/include)
    target_link_libraries(duckdb_buffer_allocator_test PRIVATE xduckdb_worker duckdb)
    add_test(NAME duckdb_buffer_allocator COMMAND duckdb_buffer_allocator_test)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME local_worker_http COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/local_worker_http.py"
        "$<TARGET_FILE:xduckdb-local-worker>" "$<TARGET_FILE:iceberg_split_test>")
    add_test(NAME remote_source_token_gap COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/remote_source_token_gap_test.py"
        "$<TARGET_FILE:xduckdb-local-worker>" "$<TARGET_FILE:iceberg_split_test>")
    add_test(NAME partitioned_join_prefetch COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/partitioned_join_prefetch.py"
        "$<TARGET_FILE:xduckdb-local-worker>" "$<TARGET_FILE:iceberg_split_test>")
endif()
