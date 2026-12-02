#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/task_update.hpp"

#include "duckdb.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void query(duckdb_connection connection, const char* sql)
{
    duckdb_result result{};
    const auto state = duckdb_query(connection, sql, &result);
    const std::string error = duckdb_result_error(&result) ? duckdb_result_error(&result) : "";
    duckdb_destroy_result(&result);
    if (state != DuckDBSuccess) {
        throw std::runtime_error(error);
    }
}

void split_boundaries()
{
    using xduckdb::iceberg::select_row_groups;
    const std::vector<xduckdb::iceberg::RowGroup> groups{{0, 4}, {1, 80}, {2, 160}};
    require(select_row_groups({"test.parquet", 0, 80, 200}, groups) ==
                std::vector<std::uint64_t>{0}, "A group at the split end belongs to the next split");
    require(select_row_groups({"test.parquet", 80, 81, 200}, groups) ==
                (std::vector<std::uint64_t>{1, 2}), "Groups at or after the split start must be selected");
    require(select_row_groups({"test.parquet", 80, 0, 200}, groups).empty(),
            "A zero-length split must yield no row groups");
    try {
        select_row_groups({"test.parquet", 1, std::numeric_limits<std::uint64_t>::max(), 200}, groups);
        throw std::runtime_error("Overflowing split was accepted");
    } catch (const std::invalid_argument&) {
    }
}

void protocol()
{
    using xduckdb::protocol::decode_iceberg_task_update;
    const std::string request = R"({
        "session": {}, "extraCredentials": {}, "tableCredentials": {},
        "fragment": {"id": "1"}, "dynamicFilterDomains": {}, "exchangeEncryptionKey": null,
        "speculative": false, "outputIds": {},
        "splitAssignments":[{"planNodeId":"17","noMoreSplits":true,"splits":[{
            "sequenceId":42,"planNodeId":"17","split":{
                "catalogHandle":"lake:normal:example",
                "connectorSplit":{"path":"s3://warehouse/test.parquet","fileFormat":"PARQUET",
                    "start":80,"length":81,"fileSize":200,"deletes":[],"partitionValues":[]}
            }
        }]}]
    })";
    auto parsed = decode_iceberg_task_update(request, "lake:normal:example");
    require(parsed.fragment == "{\"id\":\"1\"}", "Initial update must preserve its fragment");
    const auto& source = parsed.assignments.at(0);
    require(source.no_more_splits && source.plan_node == "17" && source.splits.at(0).sequence == 42 &&
                source.splits[0].file.start == 80, "Split assignment was not decoded");

    auto subsequent = request;
    const std::string original_fragment = "{\"id\": \"1\"}";
    subsequent.replace(subsequent.find(original_fragment), original_fragment.size(), "null");
    require(!decode_iceberg_task_update(subsequent, "lake:normal:example").fragment,
            "Incremental updates do not need to resend the Fragment");

    auto with_deletes = request;
    const std::string empty_deletes = "\"deletes\":[]";
    with_deletes.replace(with_deletes.find(empty_deletes), empty_deletes.size(), "\"deletes\":[{}]");
    try {
        decode_iceberg_task_update(with_deletes, "lake:normal:example");
        throw std::runtime_error("Unsupported Iceberg deletes were accepted");
    } catch (const std::invalid_argument&) {
    }
}

void parquet(duckdb_connection connection)
{
    const std::filesystem::path path = "iceberg-split-fixture.parquet";
    query(connection,
        "COPY (SELECT CASE WHEN i = 1 THEN NULL ELSE i END AS renamed_id FROM range(10000) t(i)) "
        "TO 'iceberg-split-fixture.parquet' (FORMAT parquet, FIELD_IDS {renamed_id: 17}, ROW_GROUP_SIZE 2048)");
    const auto length = std::filesystem::file_size(path);
    duckdb_result metadata{};
    const auto status = duckdb_query(connection,
        "SELECT least(data_page_offset, dictionary_page_offset) FROM parquet_metadata('iceberg-split-fixture.parquet') "
        "WHERE row_group_id = 1 AND column_id = 0", &metadata);
    const auto split = status == DuckDBSuccess && duckdb_row_count(&metadata) == 1
        ? duckdb_value_uint64(&metadata, 0, 0)
        : 0;
    duckdb_destroy_result(&metadata);
    require(split > 0 && split < length, "Parquet fixture must contain multiple row groups");
    auto first = xduckdb::iceberg::scan_bigint(connection, {path.string(), 0, split, length}, 17);
    auto rest = xduckdb::iceberg::scan_bigint(connection, {path.string(), split, length - split, length}, 17);
    require(!first.empty() && !rest.empty(), "Both adjacent splits must return rows");
    first.insert(first.end(), rest.begin(), rest.end());
    using xduckdb::protocol::decode_bigint_page;
    using xduckdb::protocol::encode_bigint_page;
    require(decode_bigint_page(encode_bigint_page(first)) == first,
            "A Trino LONG_ARRAY round-trip lost Parquet values");
    const xduckdb::protocol::BigintColumn edge{0, std::nullopt, -1,
                                               std::numeric_limits<std::int64_t>::min()};
    const auto page = encode_bigint_page(edge);
    require(decode_bigint_page(page) == edge, "BIGINT page must preserve signed values and NULL");
    try {
        decode_bigint_page(std::string_view(page).substr(0, page.size() - 1));
        throw std::runtime_error("Truncated BIGINT page was accepted");
    } catch (const std::invalid_argument&) {
    }
    std::sort(first.begin(), first.end());
    require(first.size() == 10000 && !first.front(), "Scan must preserve NULL and row count across splits");
    require(first[1] == 0, "First value of the original Parquet file was lost");
    for (std::size_t i = 2; i < first.size(); ++i) {
        require(first[i] == static_cast<std::int64_t>(i), "Parquet row lost or duplicated across splits");
    }
    std::filesystem::remove(path);
}

}

int main(int argc, char** argv)
{
    duckdb_database database = nullptr;
    duckdb_connection connection = nullptr;
    try {
        if (argc == 3) {
            const xduckdb::protocol::BigintColumn expected{0, std::nullopt, -1,
                                                           std::numeric_limits<std::int64_t>::min()};
            std::ifstream input(argv[1], std::ios::binary);
            require(input.is_open(), "Could not open the Java-generated page");
            const std::string page((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            require(xduckdb::protocol::decode_bigint_page(page) == expected, "Different Java-generated page values");
            std::ofstream output(argv[2], std::ios::binary);
            output << xduckdb::protocol::encode_bigint_page(expected);
            output.close();
            require(static_cast<bool>(output), "Could not write the native page");
            return 0;
        }
        require(argc == 1, "Usage: iceberg_split_test [<java-page> <native-page>]");
        split_boundaries();
        protocol();
        require(duckdb_open(nullptr, &database) == DuckDBSuccess, "DuckDB startup failed");
        require(duckdb_connect(database, &connection) == DuckDBSuccess, "Could not open DuckDB connection");
        query(connection, "SET autoinstall_known_extensions = false");
        query(connection, "SET autoload_known_extensions = false");
        query(connection, "SET threads = 1");
        parquet(connection);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        duckdb_disconnect(&connection);
        duckdb_close(&database);
        return 1;
    }
    duckdb_disconnect(&connection);
    duckdb_close(&database);
}
