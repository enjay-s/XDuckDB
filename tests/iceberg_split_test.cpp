#include "exchange/bigint_partition.hpp"
#include "exchange/result_buffer.hpp"
#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/task_update.hpp"
#include "task/bigint_join.hpp"
#include "task/split_queue.hpp"
#include "task/scan_task.hpp"

#include "duckdb.h"

#include <algorithm>
#include <array>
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
    const auto& split = std::get<xduckdb::protocol::IcebergSplit>(source.splits.at(0));
    require(source.no_more_splits && source.plan_node == "17" && split.sequence == 42 &&
                split.file.start == 80, "Split assignment was not decoded");

    auto subsequent = request;
    const std::string original_fragment = "{\"id\": \"1\"}";
    subsequent.replace(subsequent.find(original_fragment), original_fragment.size(), "null");
    require(!decode_iceberg_task_update(subsequent, "lake:normal:example").fragment,
            "Incremental updates do not need to resend the Fragment");

    const std::string empty_deletes = "\"deletes\":[]";
    const std::string position_delete = R"("fileRecordCount":100,"deletes":[{"content":"POSITION_DELETES",
        "format":"PARQUET","path":"s3://warehouse/position.parquet","fileSizeInBytes":90,
        "recordCount":2,"equalityFieldIds":[]}])";
    auto with_deletes = request;
    with_deletes.replace(with_deletes.find(empty_deletes), empty_deletes.size(), position_delete);
    const auto update = decode_iceberg_task_update(with_deletes, "lake:normal:example");
    const auto& data = std::get<xduckdb::protocol::IcebergSplit>(update.assignments.front().splits.front()).file;
    require(data.data_location == "s3://warehouse/test.parquet" && data.record_count == 100 &&
            data.position_deletes == std::vector<xduckdb::iceberg::PositionDelete>{{"s3://warehouse/position.parquet", 90, 2}},
            "Position delete metadata was not preserved");
    with_deletes.replace(with_deletes.find("POSITION_DELETES"), std::string("POSITION_DELETES").size(), "EQUALITY_DELETES");
    try {
        decode_iceberg_task_update(with_deletes, "lake:normal:example");
        throw std::runtime_error("Unsupported Iceberg equality deletes were accepted");
    } catch (const std::invalid_argument&) {
    }
}

void direct_exchange_location()
{
    using xduckdb::protocol::decode_iceberg_task_update;
    using xduckdb::protocol::RemoteSplit;
    const auto request = [](const std::string& uri) {
        return R"({"extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
            "fragment":{"id":"0"},"splitAssignments":[{"planNodeId":"17","noMoreSplits":true,"splits":[{
            "sequenceId":1,"planNodeId":"17","split":{"catalogHandle":"$remote:normal:remote","connectorSplit":{
            "@type":"system:io.trino.split.RemoteSplit","exchangeInput":{"@type":"direct",
            "taskId":"fixture.1.0.0","location":")" + uri + R"("}}}}]}]})";
    };
    const auto valid = decode_iceberg_task_update(
        request("http://192.0.2.2:8080/v1/task/fixture.1.0.0/results/1"), "lake:normal:default");
    const auto split = std::get<RemoteSplit>(valid.assignments.at(0).splits.at(0));
    require(split.host == "192.0.2.2" && split.port == 8080 && split.buffer == 1 && !split.tls,
            "Direct exchange must retain the producer endpoint and partition");
    const auto secure = decode_iceberg_task_update(
        request("https://192.0.2.2:8080/v1/task/fixture.1.0.0/results/1"), "lake:normal:default");
    const auto secure_split = std::get<RemoteSplit>(secure.assignments.at(0).splits.at(0));
    require(secure_split.tls && !(secure_split == split), "An exchange scheme change must invalidate a replayed split");
    auto changed = split;
    changed.host = "192.0.2.3";
    require(!(changed == split), "An endpoint change must invalidate a replayed split");
    for (const std::string uri : {
             "http://192.0.2.2:8080/v1/task/fixture.2.0.0/results/1",
             "http://192.0.2.2:8080/v1/task/fixture.1.0.0/results/1?debug=1",
             "http://worker.example:8080/v1/task/fixture.1.0.0/results/1",
             "http://192.0.2.2@192.0.2.3:8080/v1/task/fixture.1.0.0/results/1",
             "http://192.0.2.2:65536/v1/task/fixture.1.0.0/results/1"}) {
        try {
            decode_iceberg_task_update(request(uri), "lake:normal:default");
            throw std::runtime_error("Invalid direct exchange URI was accepted");
        } catch (const std::invalid_argument&) {
        }
    }
}

void result_buffer()
{
    xduckdb::exchange::ResultBuffer buffer(6);
    require(!buffer.read(0, 6).complete, "An empty running buffer is not complete");
    require(buffer.try_push("one") && buffer.try_push("two") && !buffer.try_push("end"),
            "The buffer must apply byte-based backpressure");
    const auto read = buffer.read(0, 1);
    require(read.pages == std::vector<std::string>{"one"} && read.next_token == 1 && !read.complete,
            "The first page must be returned even when it exceeds the requested budget");
    require(buffer.read(0, 1).pages == read.pages && buffer.buffered_bytes() == 6,
            "Reads at the same token must preserve all unacknowledged pages");
    require(buffer.read(1, 6).pages == std::vector<std::string>{"two"} && buffer.buffered_bytes() == 3,
            "A read implicitly acknowledges the prior prefix");
    require(buffer.read(0, 6).pages.empty(), "A stale token cannot replay acknowledged pages");
    buffer.acknowledge(1);
    require(buffer.try_push("end"), "Acknowledgements must release buffer credit");
    buffer.finish();
    require(!buffer.read(1, 6).complete, "The final nonempty response must not mark completion");
    const auto drained = buffer.read(3, 6);
    require(drained.complete && drained.next_token == 3 && drained.pages.empty(),
            "The empty response after the final acknowledgement must complete");
    buffer.destroy();
    require(buffer.read(4, 6).complete && buffer.buffered_bytes() == 0,
            "Destroyed buffers must release all payloads and complete later reads");
}

void identity_partitions()
{
    using xduckdb::iceberg::ColumnType;
    using xduckdb::protocol::BigintScanPlan;
    using xduckdb::protocol::Scalar;
    using xduckdb::protocol::decode_scalar_block;
    const std::string text = "DgAAAFZBUklBQkxFX1dJRFRIAQAAAAABAAAABgAAAOS4iua1tw==";
    const std::string number = "CgAAAExPTkdfQVJSQVkBAAAAAAoAAAAAAAAA";
    const std::string domain = "AwAAAFJMRQIAAAAOAAAAVkFSSUFCTEVfV0lEVEgBAAAAAAEAAAAGAAAA5LiK5rW3";
    require(decode_scalar_block(text, true) == Scalar{std::string("上海")} &&
            decode_scalar_block(domain, true, 2) == Scalar{std::string("上海")} &&
            decode_scalar_block(number, false) == Scalar{std::int64_t{10}},
            "Trino identity blocks did not decode");
    BigintScanPlan plan;
    plan.partition_specs.emplace(0, std::vector<xduckdb::iceberg::ColumnProjection>{
        {2, ColumnType::varchar}, {3, ColumnType::bigint}});
    plan.partition_constraints.emplace(2, std::string("上海"));
    xduckdb::iceberg::Split split{"part.parquet", 0, 1, 1, {}, 0, {}, 0, {text, number}};
    const auto values = xduckdb::protocol::bind_partition_values(plan, split);
    require(values.at(2) == Scalar{std::string("上海")} && values.at(3) == Scalar{std::int64_t{10}},
            "Partition values did not bind in the spec's field order");
    plan.partition_constraints.at(2) = std::string("");
    try {
        xduckdb::protocol::bind_partition_values(plan, split);
        throw std::runtime_error("A split violating its enforced partition predicate was accepted");
    } catch (const std::invalid_argument&) {
    }
    split.spec_id = 1;
    try {
        xduckdb::protocol::bind_partition_values(plan, split);
        throw std::runtime_error("An unknown partition spec was accepted");
    } catch (const std::invalid_argument&) {
    }
}

void task_splits()
{
    using xduckdb::protocol::IcebergSplit;
    using xduckdb::protocol::TaskUpdate;
    xduckdb::task::SplitQueue queue({"left", "right"});
    const TaskUpdate initial{
        "{\"id\":\"1\"}",
        {{"left", {IcebergSplit{7, {"data.parquet", 0, 100, 200}}}, false}}};
    queue.apply(initial);
    queue.apply(initial);
    require(std::get<IcebergSplit>(queue.try_pop()->split).sequence == 7 && !queue.try_pop(),
            "An initial TaskUpdate may be replayed after a lost response");
    require(!queue.input_complete(), "All declared sources must report noMoreSplits");

    const TaskUpdate invalid{
        std::nullopt,
        {{"left", {IcebergSplit{8, {"data.parquet", 100, 100, 200}}}, true}, {"unexpected", {}, true}}};
    try {
        queue.apply(invalid);
        throw std::runtime_error("Unknown source was accepted");
    } catch (const std::invalid_argument&) {
    }
    require(!queue.try_pop() && !queue.input_complete(), "Failed updates must not publish splits");
    queue.apply({std::nullopt,
                 {{"left", {IcebergSplit{8, {"data.parquet", 100, 100, 200}}}, true}, {"right", {}, true}}});
    require(std::get<IcebergSplit>(queue.try_pop()->split).sequence == 8 && queue.input_complete(),
            "Final split and empty second source must close input");
    queue.apply(initial);
    require(queue.input_complete() && !queue.try_pop(), "A stale update must not reopen a completed source");
    queue.cancel();
    queue.apply(initial);
    require(queue.input_complete() && !queue.try_pop(), "Canceled inputs must stay closed");
}

void partitioned_join(duckdb_database database)
{
    using xduckdb::protocol::BigintColumn;
    using xduckdb::protocol::BigintJoinPlan;
    using xduckdb::task::BigintJoin;
    struct Connection {
        duckdb_connection handle = nullptr;
        ~Connection() { duckdb_disconnect(&handle); }
    } matching, empty;
    require(duckdb_connect(database, &matching.handle) == DuckDBSuccess &&
            duckdb_connect(database, &empty.handle) == DuckDBSuccess, "Could not open join connections");
    const BigintJoinPlan plan{{"left", "1", 2, 1}, {"right", "2", 2, 0}, {3, 0}};
    BigintJoin first(matching.handle, plan);
    BigintJoin second(empty.handle, plan);
    const auto capacity = duckdb_vector_size();
    BigintColumn payload(capacity + 1, 99);
    BigintColumn keys(capacity + 1, 100);
    keys[0] = std::nullopt;
    keys[capacity] = -7;
    first.append(true, {payload, keys});
    first.append(true, {{std::nullopt, 42}, {-7, std::nullopt}});
    first.append(false, {{-7, std::nullopt}, {11, 12}});
    first.append(false, {{-7}, {std::nullopt}});
    second.append(true, {{1}, {-7}});
    require(!second.next(), "An empty join input must produce zero rows");

    using Row = std::array<std::optional<std::int64_t>, 2>;
    std::vector<Row> actual;
    while (const auto page = first.next()) {
        for (std::size_t row = 0; row < page->front().size(); ++row) {
            actual.push_back({(*page)[0][row], (*page)[1][row]});
        }
    }
    std::sort(actual.begin(), actual.end());
    const std::vector<Row> expected{{std::nullopt, std::nullopt}, {std::nullopt, 99}, {11, std::nullopt}, {11, 99}};
    require(actual == expected, "Join lost duplicate matches or changed NULL key and payload semantics");
}

void varchar_projection(duckdb_connection connection)
{
    using xduckdb::iceberg::ColumnType;
    using xduckdb::iceberg::ParquetScan;
    const std::filesystem::path path = "iceberg-varchar-fixture.parquet";
    query(connection,
        "COPY (SELECT i AS renamed_id, repeat('x', 180) AS renamed_label FROM range(6) t(i)) "
        "TO 'iceberg-varchar-fixture.parquet' (FORMAT parquet, FIELD_IDS {renamed_id: 17, renamed_label: 18})");
    const auto size = std::filesystem::file_size(path);
    const xduckdb::iceberg::Split split{path.string(), 0, size, size};
    ParquetScan scan(connection, split, {{18, ColumnType::varchar}, {17, ColumnType::bigint}});
    const std::string label(180, 'x');
    for (std::int64_t id = 0; id < 6; ++id) {
        const auto page = scan.next_projection(360);
        const xduckdb::protocol::VarcharColumn text{label};
        const xduckdb::protocol::BigintColumn number{id};
        require(page && page->rows == 1 && page->bytes.size() <= 360 &&
                page->bytes == xduckdb::protocol::encode_projection({text, number}, 1),
                "A bounded VARCHAR page dropped, repeated or reordered a row");
    }
    require(!scan.next_projection(360), "VARCHAR projection did not reach EOS");
    ParquetScan oversized(connection, split, {{18, ColumnType::varchar}});
    try {
        oversized.next_projection(128);
        throw std::runtime_error("An oversized VARCHAR row was accepted");
    } catch (const std::invalid_argument&) {
    }
    std::filesystem::remove(path);
}

void nullable_field_evolution(duckdb_connection connection)
{
    using xduckdb::iceberg::ColumnType;
    using xduckdb::iceberg::ParquetScan;
    const std::filesystem::path path = "iceberg-old-schema-fixture.parquet";
    query(connection,
        "COPY (SELECT 7::BIGINT AS old_name, 'old' AS payload) TO 'iceberg-old-schema-fixture.parquet' "
        "(FORMAT parquet, FIELD_IDS {old_name: 17, payload: 18})");
    const auto size = std::filesystem::file_size(path);
    const xduckdb::iceberg::Split split{path.string(), 0, size, size};
    const auto rows = xduckdb::iceberg::scan_bigint(connection, split, 17);
    require(rows == xduckdb::protocol::BigintColumn{7}, "Existing fields are bound by ID");
    ParquetScan scan(connection, split, {{99, ColumnType::bigint, true}, {100, ColumnType::varchar, true}});
    const auto page = scan.next_projection(1024);
    const xduckdb::protocol::BigintColumn number{std::nullopt};
    const xduckdb::protocol::VarcharColumn text{std::nullopt};
    require(page && page->rows == 1 && page->bytes == xduckdb::protocol::encode_projection({number, text}, 1)
            && !scan.next_projection(1024), "A file missing all selected optional fields must still contribute its row");
    const std::string partition_label = "杭州'负数";
    const auto partition_number = std::numeric_limits<std::int64_t>::min();
    ParquetScan partitioned(connection, split,
        {{18, ColumnType::varchar}, {99, ColumnType::bigint}}, {},
        {{18, partition_label}, {99, partition_number}});
    const auto partition_page = partitioned.next_projection(1024);
    require(partition_page && partition_page->rows == 1 &&
            partition_page->bytes == xduckdb::protocol::encode_projection(
                {xduckdb::protocol::VarcharColumn{partition_label}, xduckdb::protocol::BigintColumn{partition_number}}, 1),
            "Identity values must reconstruct absent columns and take precedence over physical values");
    require(!partitioned.next_projection(1024), "Partition projection did not reach EOS");
    for (const auto& field : {xduckdb::iceberg::ColumnProjection{99, ColumnType::bigint},
                              xduckdb::iceberg::ColumnProjection{18, ColumnType::bigint, true}}) {
        try {
            ParquetScan invalid(connection, split, {field});
            throw std::runtime_error("A missing required or physically incompatible field was accepted");
        } catch (const std::invalid_argument&) {
        }
    }
    std::filesystem::remove(path);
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

    const std::filesystem::path delete_path = "iceberg-position-delete-fixture.parquet";
    query(connection,
        "COPY (SELECT * FROM (VALUES ('local:///a.parquet', 0::BIGINT), ('local:///a.parquet', 2048), "
        "('local:///a.parquet', 2048), ('local:///a.parquet', 9999), ('local:///b.parquet', 5000)) "
        "t(renamed_path, renamed_pos)) TO 'iceberg-position-delete-fixture.parquet' "
        "(FORMAT parquet, FIELD_IDS {renamed_path: 2147483546, renamed_pos: 2147483545})");
    auto scan_with_deletes = [&](std::uint64_t start, std::uint64_t bytes) {
        return xduckdb::iceberg::scan_bigint(connection,
            {path.string(), start, bytes, length, {{delete_path.string(), std::filesystem::file_size(delete_path), 5}},
             10000, "local:///a.parquet"},
            17);
    };
    auto surviving = scan_with_deletes(0, split);
    const auto remaining = scan_with_deletes(split, length - split);
    surviving.insert(surviving.end(), remaining.begin(), remaining.end());
    std::sort(surviving.begin(), surviving.end());
    auto expected = first;
    for (const auto deleted : {0, 2048, 9999}) {
        const auto found = std::find(expected.begin(), expected.end(), deleted);
        require(found != expected.end(), "Fixture is missing a row targeted by the delete");
        expected.erase(found);
    }
    require(surviving == expected, "Position deletes must use absolute row positions and the original data path");
    std::filesystem::remove(delete_path);

    const std::string fragment = R"({
        "id":"1","partitionedSources":["17"],"languageFunctions":{},
        "outputPartitioningScheme":{
            "partitioning":{"handle":{"catalogHandle":null,"scaleWriters":false,
                "connectorHandle":{"partitioning":"SINGLE","function":"SINGLE"}},"arguments":[]},
            "outputLayout":[{"name":"id","type":"bigint"}],"replicateNullsAndAny":false
        },
        "root":{"@type":"tableScan","id":"17","updateTarget":false,
            "outputSymbols":[{"name":"id","type":"bigint"}],
            "table":{"catalogHandle":"lake:normal:example","connectorHandle":{
                "tableType":"DATA","formatVersion":2,"limit":null,"nameMappingJson":null,
                "enforcedPredicate":{"columnDomains":[]},"unenforcedPredicate":{"columnDomains":[]},
                "storageProperties":{}
            }},
            "assignments":{"6|bigint|id":{"type":"bigint","baseType":"bigint","path":[],
                "baseColumnIdentity":{"id":17,"typeCategory":"PRIMITIVE"}}}
        }
    })";
    const auto schema_plan = [&](std::string_view field_properties) {
        auto with_schema = fragment;
        const std::string marker = "\"storageProperties\":{}";
        const std::string schema = R"("tableSchemaJson":"{\"type\":\"struct\",\"fields\":[{\"id\":17,\"type\":\"long\",)" +
            std::string(field_properties) + R"(}]}","storageProperties":{})";
        with_schema.replace(with_schema.find(marker), marker.size(), schema);
        return xduckdb::protocol::decode_bigint_scan_plan(with_schema, "lake:normal:example");
    };
    require(schema_plan(R"(\"required\":false)").columns.at(0).missing_is_null &&
            !schema_plan(R"(\"required\":true)").columns.at(0).missing_is_null &&
            !schema_plan(R"(\"required\":false,\"initial-default\":42)").columns.at(0).missing_is_null,
            "Only optional Iceberg fields without an initial default may synthesize a missing NULL");
    const std::string prefix = R"({"extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},
        "outputIds":{"@type":"pipelined","version":1,"type":"PARTITIONED","noMoreBufferIds":true,"buffers":{"0":0}},
        "speculative":false,"fragment":)";
    const auto initial = prefix + fragment + R"(,"splitAssignments":[]})";
    const auto request = [&](std::uint64_t sequence, std::uint64_t start, std::uint64_t bytes, bool last) {
        return prefix + R"(null,"splitAssignments":[{"planNodeId":"17","noMoreSplits":)" +
            (last ? "true" : "false") + R"(,"splits":[{"sequenceId":)" + std::to_string(sequence) +
            R"(,"planNodeId":"17","split":{"catalogHandle":"lake:normal:example","connectorSplit":{
                "path":")" + std::filesystem::absolute(path).string() + R"(","fileFormat":"PARQUET","start":)" +
            std::to_string(start) + R"(,"length":)" + std::to_string(bytes) +
            R"(,"fileSize":)" + std::to_string(length) + R"(,"deletes":[],"partitionValues":[]}}}]}]})";
    };
    using xduckdb::task::ScanState;
    xduckdb::task::ScanTask task(connection, "lake:normal:example", ".", initial, 20 * 1024);
    require(task.step() == ScanState::waiting_for_input, "Task must remain open before split delivery");
    const auto early = request(1, 0, split, false);
    task.update(early);
    task.update(early);
    task.update(request(2, split, length - split, true));
    bool blocked = false;
    bool complete = false;
    std::uint64_t token = 0;
    xduckdb::protocol::BigintColumn received;
    for (int attempt = 0; attempt != 100 && !complete; ++attempt) {
        const auto state = task.step();
        if (state == ScanState::blocked_on_output || state == ScanState::draining) {
            blocked |= state == ScanState::blocked_on_output;
            const auto output = task.results(token, 20 * 1024);
            for (const auto& page : output.pages) {
                auto rows = decode_bigint_page(page);
                received.insert(received.end(), rows.begin(), rows.end());
            }
            token = output.next_token;
            task.acknowledge(token);
            complete = output.complete;
        }
    }
    require(complete && blocked, "Streaming task must exercise backpressure and eventually drain");
    task.finish_results();
    std::sort(received.begin(), received.end());
    require(received == first && task.state() == ScanState::finished,
            "Plan-to-Page task lost, duplicated, or reordered typed values incorrectly");

    auto filtered = initial;
    const auto domain = filtered.find("\"columnDomains\":[]");
    filtered.insert(domain + std::string("\"columnDomains\":[").size(), "{}");
    try {
        xduckdb::task::ScanTask unsupported(connection, "lake:normal:example", ".", filtered, 20 * 1024);
        throw std::runtime_error("The Task accepted an unimplemented Iceberg predicate");
    } catch (const std::invalid_argument&) {
    }
    xduckdb::task::ScanTask canceled(connection, "lake:normal:example", ".", initial, 20 * 1024);
    canceled.update(early);
    require(canceled.step() == ScanState::running, "Task did not enter its first scan");
    canceled.cancel();
    require(canceled.step() == ScanState::canceled && canceled.results(0, 100).complete,
            "Canceled task did not release scan and buffered output");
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
            const std::string java_response = std::string(argv[1]) + ".response";
            std::ifstream response(java_response, std::ios::binary);
            require(response.is_open(), "Could not open the Java-generated exchange response");
            const std::string body((std::istreambuf_iterator<char>(response)), std::istreambuf_iterator<char>());
            const std::vector<xduckdb::protocol::BigintColumn> batch{expected, expected};
            require(xduckdb::protocol::decode_bigint_pages(body) == batch, "Different Java-generated exchange response");
            auto corrupted = body;
            corrupted.back() ^= 1;
            try {
                xduckdb::protocol::decode_bigint_pages(corrupted);
                throw std::runtime_error("Corrupted exchange checksum was accepted");
            } catch (const std::invalid_argument&) {
            }
            std::ofstream output(argv[2], std::ios::binary);
            output << xduckdb::protocol::encode_bigint_page(expected);
            output.close();
            require(static_cast<bool>(output), "Could not write the native page");
            std::ofstream output_response(std::string(argv[2]) + ".response", std::ios::binary);
            output_response << xduckdb::protocol::encode_bigint_pages(batch);
            output_response.close();
            require(static_cast<bool>(output_response), "Could not write the native exchange response");
            const xduckdb::protocol::BigintPage columns{expected, {std::nullopt, INT64_MAX, std::nullopt, 42}};
            const auto read_file = [](const std::string& path) {
                std::ifstream file(path, std::ios::binary);
                require(file.is_open(), "Could not read the Java multi-column fixture");
                return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
            };
            require(xduckdb::protocol::decode_bigint_columns(read_file(std::string(argv[1]) + ".columns")) == columns,
                    "Java multi-column page did not decode");
            require(xduckdb::protocol::decode_bigint_column_pages(read_file(std::string(argv[1]) + ".columns.response")) ==
                    std::vector<xduckdb::protocol::BigintPage>{columns}, "Java multi-column exchange response did not decode");
            const auto multi = xduckdb::protocol::encode_bigint_columns(columns);
            std::ofstream(std::string(argv[2]) + ".columns", std::ios::binary) << multi;
            std::ofstream(std::string(argv[2]) + ".columns.response", std::ios::binary)
                << xduckdb::protocol::frame_serialized_pages({multi});
            const xduckdb::protocol::VarcharColumn text{"上海", std::nullopt, "", "café 🌏"};
            const auto mixed = xduckdb::protocol::encode_projection({text, expected}, expected.size());
            require(mixed == read_file(std::string(argv[1]) + ".varchar"), "Different Trino VARCHAR page bytes");
            std::ofstream(std::string(argv[2]) + ".varchar", std::ios::binary) << mixed;
            const xduckdb::protocol::BigintColumn keys{0, std::nullopt, -1, INT64_MIN, INT64_MAX, 1, -5, 5, 8, 123456789012345};
            std::ofstream partitions(std::string(argv[2]) + ".partitions");
            for (const std::uint32_t buckets : {2, 3, 8, 127}) {
                std::vector<std::uint32_t> mapping;
                for (std::uint32_t bucket = 0; bucket < buckets; ++bucket) {
                    mapping.push_back((buckets - bucket) * 7);
                }
                for (const auto key : keys) {
                    partitions << xduckdb::exchange::bigint_partition(key, mapping) << '\n';
                }
            }
            partitions.close();
            require(static_cast<bool>(partitions), "Could not write the native hash partitions");
            return 0;
        }
        require(argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--make-fixture"),
                "Usage: iceberg_split_test [--make-fixture | <java-page> <native-page>]");
        split_boundaries();
        protocol();
        direct_exchange_location();
        result_buffer();
        identity_partitions();
        task_splits();
        require(duckdb_open(nullptr, &database) == DuckDBSuccess, "DuckDB startup failed");
        require(duckdb_connect(database, &connection) == DuckDBSuccess, "Could not open DuckDB connection");
        query(connection, "SET autoinstall_known_extensions = false");
        query(connection, "SET autoload_known_extensions = false");
        query(connection, "SET threads = 1");
        if (argc == 2 && std::string_view(argv[1]) == "--make-fixture") {
            query(connection,
                "COPY (SELECT CASE WHEN i = 1 THEN NULL ELSE i END AS renamed_id FROM range(1000000) t(i)) "
                "TO 'http-fixture.parquet' (FORMAT parquet, FIELD_IDS {renamed_id: 17}, ROW_GROUP_SIZE 2048)");
            query(connection,
                "COPY (SELECT i AS renamed_id FROM range(170000) t(i)) "
                "TO 'hash-http-fixture.parquet' (FORMAT parquet, FIELD_IDS {renamed_id: 17}, ROW_GROUP_SIZE 2048)");
            duckdb_disconnect(&connection);
            duckdb_close(&database);
            return 0;
        }
        parquet(connection);
        partitioned_join(database);
        varchar_projection(connection);
        nullable_field_evolution(connection);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        duckdb_disconnect(&connection);
        duckdb_close(&database);
        return 1;
    }
    duckdb_disconnect(&connection);
    duckdb_close(&database);
}
