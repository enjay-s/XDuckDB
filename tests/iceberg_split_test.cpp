#include "exchange/bigint_partition.hpp"
#include "exchange/result_buffer.hpp"
#include "iceberg/parquet_scan.hpp"
#include "iceberg/parquet_query.hpp"
#include "plan/fragment.hpp"
#include "protocol/bigint_page.hpp"
#include "protocol/task_update.hpp"
#include "task/bigint_join.hpp"
#include "task/decimal_sum.hpp"
#include "task/grouped_aggregation.hpp"
#include "task/ordered_projection.hpp"
#include "task/resource_limit.hpp"
#include "task/split_queue.hpp"
#include "task/scan_task.hpp"
#include "engine/decimal.hpp"
#include "engine/expression_evaluator.hpp"

#include "duckdb.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <thread>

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

void terminal_task_results()
{
    xduckdb::task::ScanTask failed(xduckdb::task::ScanState::failed);
    require(failed.has_buffer(0), "A terminal Task must retain its output buffer identity");
    const auto eos = failed.results(0, 7, 1024);
    require(eos.complete && eos.token == 7 && eos.next_token == 7 && eos.pages.empty(),
            "A terminal Task must preserve the requested result token at EOS");
}

void identity_partitions()
{
    using xduckdb::iceberg::ColumnType;
    using xduckdb::plan::BigintScanPlan;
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
    const auto values = xduckdb::plan::bind_partition_values(plan, split);
    require(values.at(2) == Scalar{std::string("上海")} && values.at(3) == Scalar{std::int64_t{10}},
            "Partition values did not bind in the spec's field order");
    plan.partition_constraints.at(2) = std::string("");
    try {
        xduckdb::plan::bind_partition_values(plan, split);
        throw std::runtime_error("A split violating its enforced partition predicate was accepted");
    } catch (const std::invalid_argument&) {
    }
    split.spec_id = 1;
    try {
        xduckdb::plan::bind_partition_values(plan, split);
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
        {{"left", {IcebergSplit{7, 100, {"data.parquet", 0, 100, 200}}}, false}}};
    queue.apply(initial);
    queue.apply(initial);
    require(std::get<IcebergSplit>(queue.try_pop()->split).sequence == 7 && !queue.try_pop(),
            "An initial TaskUpdate may be replayed after a lost response");
    require(!queue.input_complete(), "All declared sources must report noMoreSplits");

    const TaskUpdate invalid{
        std::nullopt,
        {{"left", {IcebergSplit{8, 100, {"data.parquet", 100, 100, 200}}}, true}, {"unexpected", {}, true}}};
    try {
        queue.apply(invalid);
        throw std::runtime_error("Unknown source was accepted");
    } catch (const std::invalid_argument&) {
    }
    require(!queue.try_pop() && !queue.input_complete() && !queue.source_sealed("left"),
            "Failed updates must not publish splits or seal a source");
    queue.apply({std::nullopt,
                 {{"left", {IcebergSplit{8, 100, {"data.parquet", 100, 100, 200}}}, true}, {"right", {}, true}}});
    require(queue.source_sealed("left") && queue.source_sealed("right") &&
            std::get<IcebergSplit>(queue.try_pop()->split).sequence == 8 && queue.input_complete(),
            "Final split and empty second source must close input");

    xduckdb::task::SplitQueue weighted_queue({"left"});
    const TaskUpdate weighted{"{\"id\":\"weighted\"}", {{{"left", {
        IcebergSplit{9, 250, {"weighted.parquet", 0, 10, 20}},
        IcebergSplit{10, 50, {"other.parquet", 0, 10, 20}},
    }, false}}}};
    weighted_queue.apply(weighted);
    const auto weighted_snapshot = weighted_queue.snapshot();
    require(weighted_snapshot.queued == 2 && weighted_snapshot.queued_weight == 300,
            "SplitQueue must sum custom raw weights");
    require(xduckdb::protocol::accumulate_split_weight(
                std::numeric_limits<std::int64_t>::max() - 1, 2) ==
                std::numeric_limits<std::int64_t>::max(),
            "Scheduler weight sums must saturate at int64 max");
    const TaskUpdate changed_weight{std::nullopt, {{{"left", {
        IcebergSplit{9, 200, {"weighted.parquet", 0, 10, 20}},
    }, false}}}};
    try {
        weighted_queue.apply(changed_weight);
        throw std::runtime_error("A replay with a different split weight was accepted");
    } catch (const std::invalid_argument&) {
    }

    const auto outer_weight_json = R"json({
        "extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
        "fragment":{"id":"outer-weight"},
        "splitAssignments":[{"planNodeId":"17","noMoreSplits":true,"splits":[{
            "sequenceId":11,"planNodeId":"17","split":{
                "catalogHandle":"lake:normal:fixture","splitWeight":350,
                "connectorSplit":{"fileFormat":"PARQUET","path":"outer.parquet","start":0,
                    "fileSize":10,"length":10,"partitionValues":[],"deletes":[]}
            }}]}]})json";
    const auto outer_weight_update = xduckdb::protocol::decode_iceberg_task_update(
        outer_weight_json, "lake:normal:fixture");
    xduckdb::task::SplitQueue outer_queue({"17"});
    outer_queue.apply(outer_weight_update);
    require(outer_queue.snapshot().queued_weight == 350, "Outer splitWeight was not accepted");

    const auto conflicting_weight_json = R"json({
        "extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
        "splitAssignments":[{"planNodeId":"17","noMoreSplits":true,"splits":[{
            "sequenceId":12,"planNodeId":"17","split":{
                "catalogHandle":"lake:normal:fixture","splitWeight":350,
                "connectorSplit":{"fileFormat":"PARQUET","splitWeight":450,"path":"conflict.parquet",
                    "start":0,"fileSize":10,"length":10,"partitionValues":[],"deletes":[]}
            }}]}]})json";
    try {
        xduckdb::protocol::decode_iceberg_task_update(conflicting_weight_json, "lake:normal:fixture");
        throw std::runtime_error("Conflicting splitWeight values were accepted");
    } catch (const std::invalid_argument&) {
    }

    const auto null_outer_weight_json = R"json({
        "extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
        "fragment":{"id":"null-outer-weight"},
        "splitAssignments":[{"planNodeId":"18","noMoreSplits":true,"splits":[{
            "sequenceId":13,"planNodeId":"18","split":{
                "catalogHandle":"lake:normal:fixture","splitWeight":null,
                "connectorSplit":{"fileFormat":"PARQUET","splitWeight":420,"path":"null-outer.parquet",
                    "start":0,"fileSize":10,"length":10,"partitionValues":[],"deletes":[]}
            }}]}]})json";
    const auto null_outer_update = xduckdb::protocol::decode_iceberg_task_update(
        null_outer_weight_json, "lake:normal:fixture");
    xduckdb::task::SplitQueue null_outer_queue({"18"});
    null_outer_queue.apply(null_outer_update);
    require(null_outer_queue.snapshot().queued_weight == 420,
            "A null outer splitWeight must not hide a valid connector weight");
    queue.apply(initial);
    require(queue.input_complete() && !queue.try_pop(), "A stale update must not reopen a completed source");
    queue.cancel();
    queue.apply(initial);
    require(queue.input_complete() && !queue.try_pop(), "Canceled inputs must stay closed");

    xduckdb::task::SplitQueueLimits capacity_limits{2, 4, 4096, 16384};
    xduckdb::task::SplitQueue capacity_queue({"left"}, capacity_limits);
    const TaskUpdate capacity_first{
        "{\"id\":\"capacity-1\"}",
        {{"left", {
            IcebergSplit{21, 100, {"capacity-1.parquet", 0, 10, 20}},
            IcebergSplit{22, 100, {"capacity-2.parquet", 0, 10, 20}},
        }, false}}};
    capacity_queue.apply(capacity_first);
    require(capacity_queue.snapshot().queued == 2, "Pending split limit should admit the first batch");
    const auto capacity_replay = capacity_first;
    capacity_queue.apply(capacity_replay);
    require(capacity_queue.snapshot().queued == 2, "Identical replay must not consume another capacity slot");
    const TaskUpdate capacity_overflow{
        std::nullopt,
        {{"left", {IcebergSplit{23, 100, {"capacity-3.parquet", 0, 10, 20}}}, false}}};
    try {
        capacity_queue.apply(capacity_overflow);
        throw std::runtime_error("Pending split capacity was not enforced");
    } catch (const xduckdb::task::SplitQueueCapacityExceeded& error) {
        require(error.queued_splits() == 2 && error.incoming_splits() == 1 && error.split_limit() == 2,
                "Capacity error must expose pending counts and limit");
        require(error.kind() == xduckdb::task::SplitQueueCapacityKind::pending_backpressure_retryable &&
                    error.retryable(),
                "Pending occupancy overflow must remain retryable backpressure");
    }
    require(capacity_queue.snapshot().queued == 2, "Rejected batch must not partially enqueue splits");
    require(capacity_queue.try_pop().has_value(), "First queued split should be consumable");
    require(capacity_queue.snapshot().queued == 1, "Pop should release pending capacity");
    capacity_queue.apply(capacity_overflow);
    require(capacity_queue.snapshot().queued == 2, "Retry after consumption should admit the split");

    xduckdb::task::SplitQueueLimits tracked_limits{0, 2, 0, 0};
    xduckdb::task::SplitQueue tracked_queue({"left"}, tracked_limits);
    tracked_queue.apply({"{\"id\":\"tracked\"}", {{"left", {
        IcebergSplit{31, 100, {"tracked-1.parquet", 0, 10, 20}},
        IcebergSplit{32, 100, {"tracked-2.parquet", 0, 10, 20}},
    }, false}}});
    require(tracked_queue.try_pop().has_value() && tracked_queue.try_pop().has_value(),
            "Tracked splits remain available for execution after pending pop");
    try {
        tracked_queue.apply({std::nullopt, {{"left", {
            IcebergSplit{33, 100, {"tracked-3.parquet", 0, 10, 20}},
        }, false}}});
        throw std::runtime_error("Tracked split capacity was not enforced after pop");
    } catch (const xduckdb::task::SplitQueueCapacityExceeded& error) {
        require(error.tracked_splits() == 2 && error.tracked_split_limit() == 2,
                "Tracked capacity must count seen splits after pop");
        require(error.kind() == xduckdb::task::SplitQueueCapacityKind::tracked_limit_permanent &&
                    !error.retryable(),
                "Tracked lifetime capacity overflow must be permanent for the same update");
    }
    tracked_queue.apply({std::nullopt, {{"left", {
        IcebergSplit{31, 100, {"tracked-1.parquet", 0, 10, 20}},
        IcebergSplit{32, 100, {"tracked-2.parquet", 0, 10, 20}},
    }, false}}});
    require(tracked_queue.snapshot().tracked_metadata_bytes > 0,
            "Snapshot must expose estimated tracked metadata bytes");

    // 指纹表只保存固定大小摘要，因此长路径不会把累计 seen 表项重新放大成完整 Split 元数据。
    xduckdb::task::SplitQueue fingerprint_queue({"left"});
    const std::string long_path(4096, 'a');
    const TaskUpdate fingerprint_first{
        "{\"id\":\"fingerprint\"}",
        {{"left", {IcebergSplit{51, 100, {long_path, 0, 10, 20}}}, false}}};
    fingerprint_queue.apply(fingerprint_first);
    require(fingerprint_queue.snapshot().tracked_metadata_bytes == 128,
            "Tracked seen state must charge the compact fingerprint entry rather than full strings");
    fingerprint_queue.apply(fingerprint_first);
    require(fingerprint_queue.snapshot().queued == 1,
            "Identical long-path replay must remain idempotent with compact fingerprints");
    const TaskUpdate fingerprint_conflict{
        std::nullopt,
        {{"left", {IcebergSplit{51, 100, {long_path + "-changed", 0, 10, 20}}}, false}}};
    try {
        fingerprint_queue.apply(fingerprint_conflict);
        throw std::runtime_error("Changed split content after fingerprint compaction was accepted");
    } catch (const std::invalid_argument&) {
    }
    require(fingerprint_queue.snapshot().queued == 1,
            "Conflict after fingerprint compaction must not add a work item");

    xduckdb::task::SplitQueueLimits metadata_limits{0, 0, 1, 0};
    xduckdb::task::SplitQueue metadata_queue({"left"}, metadata_limits);
    try {
        metadata_queue.apply({"{\"id\":\"metadata\"}", {{"left", {
            IcebergSplit{41, 100, {"metadata.parquet", 0, 10, 20}},
        }, false}}});
        throw std::runtime_error("Pending metadata capacity was not enforced");
    } catch (const xduckdb::task::SplitQueueCapacityExceeded& error) {
        require(error.metadata_limit() == 1 && error.incoming_metadata_bytes() > 1,
                "Metadata capacity error must expose conservative estimate");
        require(error.kind() == xduckdb::task::SplitQueueCapacityKind::batch_exceeds_pending_limit_permanent &&
                    !error.retryable(),
                "Single batch larger than an empty metadata limit must be permanent");
    }
    require(metadata_queue.snapshot().queued == 0, "Oversized metadata batch must remain atomic");

    xduckdb::task::SplitQueueLimits batch_count_limits{1, 0, 0, 0};
    xduckdb::task::SplitQueue batch_count_queue({"left"}, batch_count_limits);
    try {
        batch_count_queue.apply({"{\"id\":\"batch-count\"}", {{"left", {
            IcebergSplit{61, 100, {"batch-1.parquet", 0, 10, 20}},
            IcebergSplit{62, 100, {"batch-2.parquet", 0, 10, 20}},
        }, false}}});
        throw std::runtime_error("Oversized count batch was not enforced");
    } catch (const xduckdb::task::SplitQueueCapacityExceeded& error) {
        require(error.kind() == xduckdb::task::SplitQueueCapacityKind::batch_exceeds_pending_limit_permanent &&
                    !error.retryable(),
                "Batch larger than an empty count limit must be permanent");
    }
    require(batch_count_queue.snapshot().queued == 0, "Oversized count batch must remain atomic");
}

void partitioned_join(duckdb_database database)
{
    using xduckdb::protocol::BigintColumn;
    using xduckdb::plan::BigintJoinPlan;
    using xduckdb::protocol::BlockType;
    using xduckdb::plan::ScalarExpression;
    using xduckdb::protocol::VarcharColumn;
    using xduckdb::task::BigintJoin;
    struct Connection {
        duckdb_connection handle = nullptr;
        ~Connection() { duckdb_disconnect(&handle); }
    } matching, empty, filtered, anti_empty, anti_values, anti_null, right_outer, full_outer;
    require(duckdb_connect(database, &matching.handle) == DuckDBSuccess &&
            duckdb_connect(database, &empty.handle) == DuckDBSuccess &&
            duckdb_connect(database, &filtered.handle) == DuckDBSuccess, "Could not open join connections");
    const BigintJoinPlan plan{{"left", "1", 2, {1}}, {"right", "2", 2, {0}}, {3, 0}};
    BigintJoin first(matching.handle, plan);
    BigintJoin second(empty.handle, plan);
    const auto capacity = duckdb_vector_size();
    BigintColumn payload(capacity + 1, 99);
    BigintColumn keys(capacity + 1, 100);
    keys[0] = std::nullopt;
    keys[capacity] = -7;
    first.append(true, {payload, keys});
    first.append(true, {BigintColumn{std::nullopt, 42}, BigintColumn{-7, std::nullopt}});
    first.append(false, {BigintColumn{-7, std::nullopt}, BigintColumn{11, 12}});
    first.append(false, {BigintColumn{-7}, BigintColumn{std::nullopt}});
    second.append(true, {BigintColumn{1}, BigintColumn{-7}});
    require(!second.next(), "An empty join input must produce zero rows");

    using Row = std::array<std::optional<std::int64_t>, 2>;
    std::vector<Row> actual;
    while (const auto page = first.next()) {
        const auto& right = std::get<BigintColumn>(page->columns[0]);
        const auto& left = std::get<BigintColumn>(page->columns[1]);
        for (std::size_t row = 0; row < page->count; ++row) {
            actual.push_back({right[row], left[row]});
        }
    }
    std::sort(actual.begin(), actual.end());
    const std::vector<Row> expected{{std::nullopt, std::nullopt}, {std::nullopt, 99}, {11, std::nullopt}, {11, 99}};
    require(actual == expected, "Join lost duplicate matches or changed NULL key and payload semantics");

    using Op = ScalarExpression::Op;
    const BigintJoinPlan residual{
        {"left", "1", 2, {0}, {BlockType::long_array, BlockType::long_array}},
        {"right", "2", 2, {0}, {BlockType::long_array, BlockType::variable_width}},
        {1}, BigintJoinPlan::Kind::inner, ScalarExpression{Op::equal, 0, {}, 0,
            {{Op::input, 3}, {Op::constant, 0, std::string("match")}}}};
    BigintJoin filtered_join(filtered.handle, residual);
    filtered_join.append(true, {BigintColumn{1, 1, 2}, BigintColumn{12, 13, 99}});
    filtered_join.append(false, {BigintColumn{1, 1, 2}, VarcharColumn{"match", std::nullopt, "other"}});
    std::vector<std::int64_t> kept;
    while (const auto rows = filtered_join.next()) {
        require(rows->columns.size() == 1, "Join exposed a column used only by the residual predicate");
        for (const auto value : std::get<BigintColumn>(rows->columns[0])) {
            kept.push_back(value.value());
        }
    }
    std::sort(kept.begin(), kept.end());
    require(kept == std::vector<std::int64_t>{12, 13}, "Join residual changed duplicate or NULL semantics");

    BigintJoinPlan anti{{"left", "1", 1, {0}}, {"right", "2", 1, {0}}, {0}};
    anti.null_aware_anti = true;
    for (const auto [connection, build, expected] : {
            std::tuple<Connection*, BigintColumn, BigintColumn>{&anti_empty, {}, {1, 2, 2, std::nullopt}},
            {&anti_values, {1, 1}, {2, 2}}, {&anti_null, {1, std::nullopt}, {}}}) {
        require(duckdb_connect(database, &connection->handle) == DuckDBSuccess, "Could not open anti join connection");
        BigintJoin join(connection->handle, anti);
        join.append(true, {BigintColumn{1, 2, 2, std::nullopt}});
        join.append(false, {build});
        BigintColumn result;
        while (const auto page = join.next()) {
            const auto& values = std::get<BigintColumn>(page->columns[0]);
            result.insert(result.end(), values.begin(), values.end());
        }
        auto sorted = expected;
        std::sort(result.begin(), result.end());
        std::sort(sorted.begin(), sorted.end());
        require(result == sorted, "NOT IN changed duplicate, NULL or empty-input semantics");
    }

    require(duckdb_connect(database, &right_outer.handle) == DuckDBSuccess, "Could not open RIGHT JOIN connection");
    BigintJoinPlan outer{{"left", "1", 2, {0}}, {"right", "2", 2, {0}}, {1, 2}};
    outer.kind = BigintJoinPlan::Kind::right;
    outer.match_filter = ScalarExpression{Op::negate, 0, {}, 0,
        {{Op::equal, 0, {}, 0, {{Op::input, 1}, {Op::input, 3}}}}};
    BigintJoin join(right_outer.handle, outer);
    join.append(true, {BigintColumn{1, 2, 2, 3}, BigintColumn{7, 7, 8, std::nullopt}});
    join.append(false, {BigintColumn{1, 2, 3, 4}, BigintColumn{7, 7, 7, 7}});
    std::vector<Row> outer_rows;
    while (const auto page = join.next()) {
        for (std::size_t row = 0; row < page->count; ++row) {
            outer_rows.push_back({std::get<BigintColumn>(page->columns[1])[row],
                                  std::get<BigintColumn>(page->columns[0])[row]});
        }
    }
    std::sort(outer_rows.begin(), outer_rows.end());
    const std::vector<Row> expected_outer{{1, std::nullopt}, {2, 8}, {3, std::nullopt}, {4, std::nullopt}};
    require(outer_rows == expected_outer, "RIGHT JOIN must preserve rows with no TRUE match");

    require(duckdb_connect(database, &full_outer.handle) == DuckDBSuccess, "Could not open FULL JOIN connection");
    const BigintJoinPlan full{{"left", "1", 2, {0}}, {"right", "2", 2, {0}}, {1, 3}, BigintJoinPlan::Kind::full};
    BigintJoin only_right(full_outer.handle, full);
    only_right.append(false, {BigintColumn{1, std::nullopt, 1}, BigintColumn{11, 12, 13}});
    std::vector<Row> full_rows;
    while (const auto page = only_right.next()) {
        for (std::size_t row = 0; row < page->count; ++row) {
            full_rows.push_back({std::get<BigintColumn>(page->columns[0])[row],
                                 std::get<BigintColumn>(page->columns[1])[row]});
        }
    }
    std::sort(full_rows.begin(), full_rows.end());
    const std::vector<Row> expected_full{{std::nullopt, 11}, {std::nullopt, 12}, {std::nullopt, 13}};
    require(full_rows == expected_full, "FULL JOIN must emit every row of the non-empty side");
}

void streaming_join(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using xduckdb::engine::QueryPipeline;
    using Status = QueryPipeline::Status;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    BigintScanPlan fragment;
    const BigintJoinPlan first{{"left", "", 2, {0}, {bigint, text}},
                              {"right", "1", 1, {0}, {bigint}}, {0, 1, 2}, BigintJoinPlan::Kind::left};
    BigintJoinPlan second{{"third", "2", 1, {0}, {bigint}},
                          {"first", "", 3, {0}, {bigint, text, bigint}}, {0, 2, 3}};
    second.previous_output_on_right = true;
    fragment.joins = {first, second};
    const auto plan = JoinPipelinePlan::bind(fragment);
    require(plan && plan->sources.size() == 3, "Two joins must bind their three independent sources");
    const auto advance = [](JoinPipeline& pipeline) {
        for (int step = 0; step < 1000; ++step) {
            const auto status = pipeline.step();
            if (pipeline.waiting() || status == Status::finished || status == Status::output) return status;
        }
        throw std::runtime_error("Join pipeline did not advance");
    };
    {
        JoinPipeline aborted(connection, *plan);
        advance(aborted);
        require(aborted.waiting(), "Remote Join did not give up its compute slot while waiting");
    }
    JoinPipeline pipeline(connection, *plan);
    const std::string payload = "left-payload";
    const auto right = frame_serialized_pages({encode_projection({BigintColumn{1, 1, std::nullopt}}, 3)});
    const auto third = frame_serialized_pages({encode_projection({BigintColumn{1, 2, std::nullopt}}, 3)});
    const std::array<std::string, 3> frames{"", right, third};
    std::array<bool, 3> sent{};
    bool finished = false;
    std::vector<std::pair<std::int64_t, std::optional<std::int64_t>>> actual;
    for (int step = 0; step < 1000 && !finished; ++step) {
        const auto status = advance(pipeline);
        if (status == Status::finished) finished = true;
        if (status == Status::output) {
            const auto output = pipeline.output();
            const auto& key = std::get<BigintColumn>(output.columns[0]);
            const auto& values = std::get<VarcharColumn>(output.columns[1]);
            const auto& match_key = std::get<BigintColumn>(output.columns[2]);
            for (std::size_t row = 0; row < output.count; ++row) {
                require(values[row] == std::string_view(payload), "Join failed to copy the borrowed VARCHAR payload");
                actual.emplace_back(key[row].value(), match_key[row]);
            }
        }
        for (std::size_t i = 0; i < sent.size(); ++i) {
            auto& source = pipeline.source(i);
            if (!source.waiting()) continue;
            if (sent[i]) {
                source.finish();
            } else if (i == 0) {
                source.push({{BigintColumn{1, 2, std::nullopt}, VarcharColumn{payload, payload, std::nullopt}}, 3});
            } else {
                source.push(frames[i], 1);
            }
            sent[i] = true;
        }
    }
    std::sort(actual.begin(), actual.end());
    require(finished && actual == decltype(actual){{1, 1}, {1, 1}, {2, std::nullopt}},
            "Join chain lost duplicates, NULL keys or outer rows");
}

void join_planning_settings(duckdb_connection connection)
{
    using xduckdb::engine::QueryPipeline;
    using QueryPlan = QueryPipeline::Planning;
    query(connection, "SET GLOBAL enable_optimizer=true");
    {
        QueryPipeline pipeline(connection, "SELECT 1", QueryPlan::preserve_join_order);
        while (pipeline.step() != QueryPipeline::Status::finished) {}
    }
    // 继承的设置在编译后仍应跟随数据库全局值变化。
    query(connection, "SET GLOBAL enable_optimizer=false");
    query(connection, "SELECT CASE WHEN current_setting('enable_optimizer') THEN error('Session override leaked') END");
    query(connection, "SET SESSION enable_optimizer=true");
    bool rejected = false;
    try {
        QueryPipeline invalid(connection, "SELECT * FROM missing_join_source", QueryPlan::preserve_join_order);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "Invalid Join input must fail at preparation");
    query(connection, "SELECT CASE WHEN NOT current_setting('enable_optimizer') THEN error('Session setting lost') END");
    query(connection, "RESET SESSION enable_optimizer");
    query(connection, "RESET GLOBAL enable_optimizer");
}

void streaming_join_aggregation(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Op = ScalarExpression::Op;
    using Status = xduckdb::engine::QueryPipeline::Status;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    BigintScanPlan fragment;
    BigintJoinPlan join{{"probe", "1", 2, {0}, {bigint, bigint}},
                       {"build", "2", 2, {0}, {bigint, text}}, {1}};
    const std::string accepted{"a\0'b", 4};
    join.filter = ScalarExpression{Op::in, 0, {}, 0, {
        {Op::input, 3}, {Op::constant, 0, accepted}, {Op::constant}}};
    fragment.joins.push_back(std::move(join));
    GroupedAggregationPlan aggregate{};
    aggregate.partial = true;
    aggregate.input_layout = {bigint};
    aggregate.aggregates = {{GroupedAggregationPlan::Aggregate::Kind::sum_decimal,
        ScalarExpression{Op::input, 0, {}, 12}, 38, BlockType::int128_array}};
    aggregate.outputs = {{text, 0, {}}};
    fragment.grouped_aggregation = aggregate;
    const auto plan = JoinPipelinePlan::bind(fragment, true);
    require(plan && plan->partial_aggregation && plan->output == std::vector<BlockType>{text},
            "Join and PARTIAL SUM must bind a single DuckDB pipeline with a Trino state result");
    require(!JoinPipelinePlan::bind(fragment)->partial_aggregation, "Disabled Join aggregation must keep separate operators");

    for (const bool match : {true, false}) {
        const auto probe = frame_serialized_pages({encode_projection({BigintColumn{1, 1, 2}, BigintColumn{125, std::nullopt, 900}}, 3)});
        const auto build = frame_serialized_pages({encode_projection({BigintColumn{1, 1, 2, 2},
            VarcharColumn{match ? std::string_view(accepted) : "other", "other", std::nullopt, "other"}}, 4)});
        const std::array<std::string, 2> frames{probe, build};
        std::array<bool, 2> sent{};
        DecimalSum expected;
        if (match) expected.add({0, 125});
        const auto state = expected.serialize(false);
        JoinPipeline pipeline(connection, *plan);
        std::size_t output_rows = 0;
        bool finished = false;
        for (int step = 0; step < 1000 && !finished; ++step) {
            const auto status = pipeline.step();
            finished = status == Status::finished;
            if (status == Status::output) {
                const auto output = pipeline.output();
                for (const auto value : std::get<VarcharColumn>(output.columns[0])) {
                    require(value == state, "Join aggregation changed NULL or the Trino DECIMAL state bytes");
                    ++output_rows;
                }
            }
            for (std::size_t channel = 0; channel < sent.size(); ++channel) {
                auto& source = pipeline.source(channel);
                if (!source.waiting()) continue;
                if (sent[channel]) source.finish();
                else source.push(frames[channel], 1);
                sent[channel] = true;
            }
        }
        require(finished && output_rows == 1, "Scalar PARTIAL SUM must return one row, including on empty Join output");
    }
}

void streaming_join_distinct(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Op = ScalarExpression::Op;
    using Status = xduckdb::engine::QueryPipeline::Status;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    BigintScanPlan fragment;
    fragment.joins = {BigintJoinPlan{{"local", "", 2, {0}, {bigint, bigint}},
                                     {"remote", "2", 2, {0}, {bigint, text}}, {0, 3}}};
    fragment.joins.front().right.broadcast = true;
    // 非等值的左列只用于匹配，右侧保留与半连接相同的存在性语义。
    fragment.joins.front().filter = ScalarExpression{Op::negate, 0, {}, 0,
        {{Op::equal, 0, {}, 0, {{Op::input, 1}, {Op::input, 2}}}}};
    GroupedAggregationPlan keys{};
    keys.partial = true;
    keys.input_layout = {bigint, bigint};
    keys.keys = {bigint, bigint};
    keys.key_channels = {1, 0};
    keys.outputs = {{bigint, 1, {}}, {bigint, 0, {}}};
    fragment.upstream_aggregation = keys;
    keys.input_layout = {bigint, text};
    keys.keys = {bigint, text};
    keys.key_channels = {0, 1};
    keys.outputs = {{bigint, 0, {}}, {text, 1, {}}};
    fragment.grouped_aggregation = keys;
    const auto plan = JoinPipelinePlan::bind(fragment, true);
    require(plan && plan->aggregate_input && plan->partial_aggregation,
            "Distinct inputs and outputs must bind within the Join pipeline");
    require(plan->sql.find("RIGHT_SEMI") != std::string::npos,
            "Distinct over replicated INNER JOIN must use the equivalent right semi join");
    require(!JoinPipelinePlan::bind(fragment), "Join input must retain its original aggregation when fusion is disabled");

    auto left_payload = fragment;
    left_payload.joins.front().projection[0] = 1;
    require(JoinPipelinePlan::bind(left_payload, true)->sql.find("RIGHT_SEMI") == std::string::npos,
            "A projected non-key left column must retain the INNER JOIN");
    auto grouping_payload = fragment;
    grouping_payload.grouped_aggregation->outputs.pop_back();
    require(JoinPipelinePlan::bind(grouping_payload, true)->sql.find("RIGHT_SEMI") == std::string::npos,
            "An unsupported output grouping must retain the original Join");

    const auto remote = frame_serialized_pages({encode_projection({BigintColumn{1, 1, 2, 3, 4, std::nullopt},
        VarcharColumn{std::nullopt, std::nullopt, "b", "equal", "unknown", "null-key"}}, 6)});
    JoinPipeline pipeline(connection, *plan);
    std::array<bool, 2> sent{};
    std::vector<std::pair<std::int64_t, std::optional<std::string>>> rows;
    bool finished = false;
    for (int step = 0; step < 1000 && !finished; ++step) {
        const auto status = pipeline.step();
        finished = status == Status::finished;
        if (status == Status::output) {
            const auto output = pipeline.output();
            const auto& numbers = std::get<BigintColumn>(output.columns[0]);
            const auto& labels = std::get<VarcharColumn>(output.columns[1]);
            for (std::size_t row = 0; row < output.count; ++row) {
                rows.emplace_back(numbers[row].value(), labels[row] ?
                    std::optional<std::string>(std::string(*labels[row])) : std::nullopt);
            }
        }
        for (std::size_t channel = 0; channel < sent.size(); ++channel) {
            auto& source = pipeline.source(channel);
            if (!source.waiting()) continue;
            if (sent[channel]) {
                source.finish();
            } else if (channel == 0) {
                source.push({{BigintColumn{1, 1, 1, 2, 3, 4, std::nullopt},
                              BigintColumn{1, 1, 10, 9, 3, std::nullopt, 9}}, 7});
            } else {
                source.push(remote, 1);
            }
            sent[channel] = true;
        }
    }
    std::sort(rows.begin(), rows.end());
    require(finished && rows == decltype(rows){{1, std::nullopt}, {2, "b"}},
            "Join DISTINCT changed duplicate rows, NULL grouping keys or input column order");
}

void streaming_right_join_local_aggregation(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Op = ScalarExpression::Op;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Status = xduckdb::engine::QueryPipeline::Status;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    const auto boolean = BlockType::bit_array;
    BigintScanPlan fragment;
    BigintJoinPlan join{{"left", "3", 3, {0}, {bigint, bigint, boolean}},
                        {"right", "4", 4, {0}, {bigint, bigint, text, bigint}}, {3, 4, 5, 6, 2}};
    join.kind = BigintJoinPlan::Kind::right;
    join.match_filter = ScalarExpression{Op::negate, 0, {}, 0, {{Op::equal, 0, {}, 0, {
        {Op::input, 1}, {Op::input, 4}}}}};
    fragment.joins.push_back(std::move(join));
    fragment.aggregate_join_right = true;
    fragment.join_input_projection = {{bigint, ScalarExpression{Op::input, 0}},
        {bigint, ScalarExpression{Op::input, 1}}, {text, ScalarExpression{Op::input, 2}}, {bigint, {}}};
    GroupedAggregationPlan distinct{};
    distinct.input_layout = {bigint, bigint, text, bigint};
    distinct.keys = distinct.input_layout;
    distinct.key_channels = {0, 1, 2, 3};
    distinct.outputs = {{bigint, 0, {}}, {bigint, 1, {}}, {text, 2, {}}, {bigint, 3, {}}};
    fragment.upstream_aggregation = distinct;

    GroupedAggregationPlan any{};
    any.partial = true;
    any.input_layout = {bigint, bigint, text, bigint, boolean};
    any.keys = distinct.keys;
    any.key_channels = distinct.key_channels;
    any.aggregates = {{Kind::bool_or, ScalarExpression{Op::input, 4}, 0, boolean}};
    any.outputs = distinct.outputs;
    any.outputs.push_back({boolean, 4, {}});
    fragment.intermediate_aggregation = any;
    any.partial = false;
    any.outputs = {{text, 2, {}}, {boolean, 4, {}}};
    fragment.finalize_local_aggregation = any;

    GroupedAggregationPlan count{};
    count.partial = true;
    count.input_layout = {text, boolean};
    count.keys = {text};
    count.key_channels = {0};
    count.aggregates = {{Kind::count, {}, 0, bigint}};
    count.outputs = {{text, 0, {}}, {bigint, 1, {}}};
    count.filter = ScalarExpression{Op::negate, 0, {}, 0, {{Op::coalesce, 0, {}, 0, {
        {Op::input, 1}, {Op::constant, 0, Int128{0, 0}}}}}};
    fragment.grouped_aggregation = count;

    require(!JoinPipelinePlan::bind(fragment), "Disabled aggregate fusion must leave the Task operator plan in place");
    const auto plan = JoinPipelinePlan::bind(fragment, true, std::numeric_limits<std::int64_t>::min());
    require(plan && plan->aggregations == 4 && plan->aggregate_input && plan->partial_aggregation &&
            plan->output == std::vector<BlockType>{text, bigint},
            "RIGHT JOIN and four aggregates must bind with their Trino output layout");
    fragment.grouped_aggregation->filter = ScalarExpression{Op::is_null};
    const auto unsupported = JoinPipelinePlan::bind(fragment, true);
    require(unsupported && unsupported->aggregations == 1 && !unsupported->partial_aggregation,
            "Unsupported output expression must keep the whole local aggregation chain outside DuckDB");

    const auto left = frame_serialized_pages({encode_projection(
        {BigintColumn{10, 20, 20, 30, 40, std::nullopt}, BigintColumn{7, 8, 8, std::nullopt, 9, 1},
         BooleanColumn{true, true, true, true, false, true}}, 6)});
    const auto right = frame_serialized_pages({encode_projection(
        {BigintColumn{10, 10, 10, 20, 20, 30, 40, std::nullopt, 10}, BigintColumn{7, 7, 7, 7, 8, 7, 7, 7, 7},
         VarcharColumn{"same", "same", "same", "excluded", "keep", "keep", "keep", std::nullopt, std::nullopt},
         BigintColumn{99, 99, 100, 1, 2, 3, 4, 5, 6}}, 9)});
    for (const bool empty_probe : {false, true}) {
        JoinPipeline pipeline(connection, *plan);
        std::array<bool, 2> sent{empty_probe, false};
        std::vector<std::pair<std::optional<std::string>, std::int64_t>> rows;
        bool finished = false;
        for (int step = 0; step < 1000 && !finished; ++step) {
            const auto status = pipeline.step();
            finished = status == Status::finished;
            if (status == Status::output) {
                const auto output = pipeline.output();
                const auto& names = std::get<VarcharColumn>(output.columns[0]);
                const auto& counts = std::get<BigintColumn>(output.columns[1]);
                for (std::size_t index = 0; index < output.count; ++index) {
                    rows.emplace_back(names[index] ? std::optional<std::string>(std::string(*names[index])) : std::nullopt,
                                      counts[index].value());
                }
            }
            for (std::size_t channel = 0; channel < sent.size(); ++channel) {
                auto& source = pipeline.source(channel);
                if (!source.waiting()) continue;
                if (sent[channel]) source.finish();
                else source.push(channel == 0 ? left : right, 1);
                sent[channel] = true;
            }
        }
        std::sort(rows.begin(), rows.end());
        decltype(rows) expected{{std::nullopt, 2}, {"keep", 3}, {"same", 2}};
        if (empty_probe) expected.insert(expected.begin() + 1, {"excluded", 1});
        require(finished && rows == expected,
                "Local Join aggregation changed NULL matching, deduplication or the cardinality of assigned IDs");
    }
}

void streaming_left_unique_single_bool_or(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Op = ScalarExpression::Op;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    const auto integer = BlockType::int_array;
    const auto boolean = BlockType::bit_array;

    // 通道顺序与 Run156 q21 真实 Fragment 一致。右侧物理列保留 residual 使用的 suppkey_38。
    BigintScanPlan fragment;
    BigintJoinPlan join{
        {"1748", "3", 10, {3}, {bigint, text, bigint, bigint, integer, integer, text, text, boolean, bigint}},
        {"1334", "8", 3, {1}, {boolean, bigint, bigint}},
        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10}};
    join.kind = BigintJoinPlan::Kind::left;
    join.right.broadcast = true;
    join.match_filter = ScalarExpression{Op::negate, 0, {}, 0, {{Op::equal, 0, {}, 0, {
        {Op::input, 12}, {Op::input, 0}}}}};
    fragment.joins.push_back(std::move(join));
    fragment.aggregate_join_right = false;

    GroupedAggregationPlan distinct{};
    distinct.input_layout = {bigint, text, bigint, bigint, integer, integer, text, text, bigint};
    distinct.keys = distinct.input_layout;
    distinct.key_channels = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    distinct.outputs = {{bigint, 0, {}}, {text, 1, {}}, {bigint, 2, {}}, {bigint, 3, {}},
                       {integer, 4, {}}, {integer, 5, {}}, {text, 6, {}}, {text, 7, {}},
                       {bigint, 8, {}}};
    fragment.upstream_aggregation = distinct;

    GroupedAggregationPlan exists{};
    exists.raw_input = true;
    exists.input_layout = {bigint, text, bigint, bigint, integer, integer, text, text, boolean, bigint, boolean};
    exists.keys = {bigint, text, bigint, bigint, integer, integer, text, text, boolean, bigint};
    exists.key_channels = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    exists.aggregates = {{Kind::bool_or, ScalarExpression{Op::input, 10}, 0, boolean}};
    exists.outputs = {{text, 1, {}}, {boolean, 10, {}}};
    fragment.finalize_local_aggregation = exists;

    GroupedAggregationPlan count{};
    count.partial = true;
    count.input_layout = {text, boolean};
    count.keys = {text};
    count.key_channels = {0};
    count.aggregates = {{Kind::count, {}, 0, bigint}};
    count.outputs = {{text, 0, {}}, {bigint, 1, {}}};
    count.filter = ScalarExpression{Op::negate, 0, {}, 0, {{Op::coalesce, 0, {}, 0, {
        {Op::input, 1}, ScalarExpression{Op::constant, 0, Int128{0, 0}}}}}};
    fragment.grouped_aggregation = count;

    require(!JoinPipelinePlan::bind(fragment, true, 123, true),
            "The left UniqueId raw SINGLE chain must safely fall back to C++ join");

    GroupedAggregation upstream(*fragment.upstream_aggregation, nullptr);
    upstream.add(xduckdb::iceberg::ProjectedRows{{
        BigintColumn{10, 10, 20, 30, 40, std::nullopt},
        VarcharColumn{"same", "same", "two", "keep", "null-name", "none"},
        BigintColumn{1, 1, 2, 3, 4, 5},
        BigintColumn{100, 100, 200, 300, 400, 500},
        Int32Column{1, 1, 2, 3, 4, 5}, Int32Column{6, 6, 7, 8, 9, 10},
        VarcharColumn{"O", "O", "F", "F", "P", "P"},
        VarcharColumn{"supplier", "supplier", "two", "keep", "null", "none"},
        BigintColumn{9001, 9001, 9003, 9004, 9005, 9006}}, 6});

    BigintJoin join_execution(connection, fragment.joins.front());
    std::size_t unique_id = 1;
    while (const auto rows = upstream.next(4096)) {
        ProjectionPage projected;
        for (std::size_t channel = 0; channel < 8; ++channel) {
            projected.push_back(rows->columns[channel]);
        }
        projected.push_back(BooleanColumn(rows->count, false));
        BigintColumn unique_ids;
        for (std::size_t row = 0; row < rows->count; ++row) {
            unique_ids.push_back(static_cast<std::int64_t>(unique_id++));
        }
        projected.push_back(std::move(unique_ids));
        join_execution.append(true, std::move(projected));
    }
    join_execution.append(false, ProjectionPage{
        BooleanColumn{true, false, false, true, true, std::nullopt},
        BigintColumn{100, 100, 200, 300, 500, 500},
        BigintColumn{1, 10, 99, 30, std::nullopt, 50}});

    GroupedAggregation single(*fragment.finalize_local_aggregation, nullptr);
    while (const auto rows = join_execution.next()) {
        single.add(*rows);
    }

    GroupedAggregation outer(*fragment.grouped_aggregation, nullptr);
    while (const auto rows = single.next(4096)) {
        outer.add(*rows);
    }
    std::vector<std::pair<std::optional<std::string>, std::int64_t>> actual;
    while (const auto rows = outer.next(4096)) {
        const auto& names = std::get<VarcharColumn>(rows->columns[0]);
        const auto& counts = std::get<BigintColumn>(rows->columns[1]);
        for (std::size_t index = 0; index < rows->count; ++index) {
            actual.emplace_back(names[index] ? std::optional<std::string>(*names[index]) : std::nullopt,
                                counts[index].value());
        }
    }
    std::sort(actual.begin(), actual.end());
    require(actual == (std::vector<std::pair<std::optional<std::string>, std::int64_t>>{
        {"keep", 1}, {"none", 1}, {"null-name", 1}, {"two", 1}}),
        "Left UniqueId, outer join condition, bool_or and outer count changed q21 semantics");
}

void external_join()
{
    using xduckdb::protocol::BigintColumn;
    using xduckdb::plan::BigintJoinPlan;
    using xduckdb::protocol::BlockType;
    using xduckdb::protocol::VarcharColumn;
    using xduckdb::task::BigintJoin;
    struct Instance {
        duckdb_database database = nullptr;
        duckdb_connection connection = nullptr;
        ~Instance()
        {
            duckdb_disconnect(&connection);
            duckdb_close(&database);
        }
    } instance;
    require(duckdb_open(nullptr, &instance.database) == DuckDBSuccess &&
            duckdb_connect(instance.database, &instance.connection) == DuckDBSuccess, "Could not open external join");
    query(instance.connection, "SET threads = 1");
    query(instance.connection, "SET memory_limit = '24MiB'");
    query(instance.connection, "SET max_temp_directory_size = '256MiB'");
    const BigintJoinPlan plan{
        {"left", "1", 2, {0}, {BlockType::long_array, BlockType::variable_width}},
        {"right", "2", 1, {0}}, {0, 1}};
    BigintJoin join(instance.connection, plan);
    constexpr std::int64_t row_count = 320000;
    constexpr std::int64_t batch_size = 2048;
    // 二进制载荷保留每行的身份，避免只校验 Join 行数。
    const std::string payload(160, 'x');
    const VarcharColumn payloads(batch_size, payload);
    for (std::int64_t start = 0; start < row_count; start += batch_size) {
        BigintColumn keys;
        const auto count = std::min(batch_size, row_count - start);
        for (std::int64_t offset = 0; offset < count; ++offset) {
            keys.push_back(start + offset);
        }
        join.append(true, {keys, VarcharColumn(payloads.begin(), payloads.begin() + count)});
    }
    join.append(false, {BigintColumn{1, 160000, 319999, row_count, std::nullopt}});
    duckdb_result spill{};
    const auto spill_status = duckdb_query(instance.connection, "SELECT count(*) FROM duckdb_temporary_files()", &spill);
    const auto spilled = spill_status == DuckDBSuccess && duckdb_value_int64(&spill, 0, 0) > 0;
    duckdb_destroy_result(&spill);
    require(spilled, "Large Join inputs must use DuckDB-managed spill under a constrained memory budget");
    std::vector<std::int64_t> matches;
    while (const auto result = join.next()) {
        const auto& keys = std::get<BigintColumn>(result->columns[0]);
        const auto& values = std::get<VarcharColumn>(result->columns[1]);
        for (std::size_t row = 0; row < result->count; ++row) {
            require(keys[row].has_value() && values[row] == payload, "External join changed the input values");
            matches.push_back(*keys[row]);
        }
    }
    std::sort(matches.begin(), matches.end());
    require(matches == std::vector<std::int64_t>{1, 160000, 319999}, "External join lost or duplicated matches");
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
    const auto partitioned_metrics = partitioned.input_metrics();
    require(partitioned_metrics.processed_rows == 1 &&
            partitioned_metrics.processed_bytes == 5 + partition_label.size() + 9,
            "Processed input must include identity partition columns in returned Pages");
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

void final_aggregation_pipeline(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Op = ScalarExpression::Op;
    using Status = xduckdb::engine::QueryPipeline::Status;
    const auto text = BlockType::variable_width;
    const auto bigint = BlockType::long_array;
    const auto wide = BlockType::int128_array;
    xduckdb::engine::RemotePageStream::register_function(connection);
    FinalAggregationPlan::register_functions(connection);
    BigintScanPlan input;
    input.remote_fragment = "1";
    auto& group = input.grouped_aggregation.emplace();
    group.input_layout = {text, text, text, bigint};
    group.keys = {text};
    group.key_channels = {0};
    group.aggregates = {
        {Kind::sum_decimal, ScalarExpression{Op::input, 1}, 38, wide},
        {Kind::avg_decimal, ScalarExpression{Op::input, 2}, 12, bigint},
        {Kind::count, ScalarExpression{Op::input, 3}, 0, bigint},
    };
    group.outputs = {{text, 0, {}}, {wide, 1, {}}, {bigint, 2, {}}, {bigint, 3, {}}};
    const auto plan = FinalAggregationPlan::bind(input);
    require(plan.has_value(), "Valid FINAL RemoteSource aggregation did not bind");
    using xduckdb::engine::RemoteQueryPipeline;
    const auto wait = [](RemoteQueryPipeline& pipeline) {
        for (int attempt = 0; attempt < 1000 && !pipeline.input().waiting(); ++attempt) {
            const auto state = pipeline.step();
            require(state == Status::running || state == Status::waiting, "FINAL produced output before EOS");
        }
        require(pipeline.input().waiting(), "FINAL pipeline did not park at its source");
    };
    {
        RemoteQueryPipeline canceled(connection, plan->sql, group.input_layout, plan->intermediate);
        wait(canceled);
    }
    // 关闭挂起查询后同一连接可以启动新的 source。
    auto pipeline = std::make_unique<RemoteQueryPipeline>(connection, plan->sql, group.input_layout, plan->intermediate);
    // 本用例固定单个 DuckDB 线程，分别构造先登记和先挂起两种顺序。回调重读状态验证锁已释放。
    int wakes = 0;
    const auto wake = [&] {
        require(pipeline->input().waiting(), "Source notified before publishing its waiter");
        ++wakes;
    };
    pipeline->input().wake_on_input(wake);
    require(wakes == 0, "Idle source generated a spurious wakeup");
    wait(*pipeline);
    require(wakes == 1, "DuckDB input request did not wake the producer");
    DecimalSum sum;
    const Int128 large{4878909776184769953LL, 618659596260605952ULL};
    sum.add(large);
    sum.add(large);
    const auto carried = sum.serialize(false);
    DecimalSum negative;
    negative.add({-large.high - 1, std::uint64_t{0} - large.low});
    const auto negative_state = negative.serialize(false);
    DecimalSum first_avg;
    first_avg.add({0, 2});
    first_avg.add({0, 3});
    const auto first_avg_state = first_avg.serialize(true);
    DecimalSum second_avg;
    second_avg.add({0, 3});
    second_avg.add({0, 4});
    const auto second_avg_state = second_avg.serialize(true);
    pipeline->input().push(frame_serialized_pages({encode_projection({
        VarcharColumn{"a", std::nullopt}, VarcharColumn{*carried, std::nullopt},
        VarcharColumn{*first_avg_state, std::nullopt}, BigintColumn{2, 0}}, 2)}), 1);
    wait(*pipeline);
    require(wakes == 1, "Previous wakeup was reused");
    pipeline->input().wake_on_input(wake);
    require(wakes == 2, "Missed an input request before wakeup registration");
    pipeline->input().push(frame_serialized_pages({encode_projection({
        VarcharColumn{"a"}, VarcharColumn{*negative_state}, VarcharColumn{*second_avg_state}, BigintColumn{2}}, 1)}), 1);
    wait(*pipeline);
    pipeline->input().finish();
    pipeline->input().wake_on_input(wake);
    require(wakes == 2, "Closed source generated a wakeup");
    std::size_t count = 0;
    bool done = false;
    for (int attempt = 0; attempt < 1000 && !done; ++attempt) {
        const auto state = pipeline->step();
        if (state == Status::finished) done = true;
        if (state != Status::output) continue;
        const auto rows = pipeline->output();
        for (std::size_t row = 0; row < rows.count; ++row) {
            const auto key = std::get<VarcharColumn>(rows.columns[0])[row];
            const auto sum = std::get<Int128Column>(rows.columns[1])[row];
            const auto average = std::get<BigintColumn>(rows.columns[2])[row];
            const auto partial_count = std::get<BigintColumn>(rows.columns[3])[row];
            require(key ? (*key == "a" && sum && sum->high == large.high && sum->low == large.low &&
                           average == 3 && partial_count == 4)
                        : (!sum && !average && partial_count == 0),
                    "FINAL changed NULL, DECIMAL carry, average or COUNT");
            ++count;
        }
    }
    require(done && count == 2, "FINAL did not produce both groups");
    pipeline.reset();

    {
        RemoteQueryPipeline rejected(connection, plan->sql, group.input_layout, plan->intermediate);
        wait(rejected);
        const std::string key(1024 * 1024, 'x');
        rejected.input().push(frame_serialized_pages({encode_projection({
            VarcharColumn{key}, VarcharColumn{std::nullopt}, VarcharColumn{std::nullopt}, BigintColumn{0}}, 1)}), 1);
        bool limit_hit = false;
        for (int attempt = 0; attempt < 1000 && !limit_hit; ++attempt) {
            try {
                const auto state = rejected.step();
                require(state == Status::running || state == Status::waiting, "Oversized row reached FINAL output");
            } catch (const ResourceLimitExceeded&) {
                limit_hit = true;
            }
        }
        require(limit_hit, "FINAL source did not enforce its vector byte budget");
    }
    // 同时停住两个 reader，再分批投递。多次封口不得重复回调或遗漏挂起任务。
    query(connection, "SET threads = 2");
    for (const bool cancel : {true, false}) {
        RemoteQueryPipeline parallel(connection, "SELECT c0, count(*) FROM xduckdb_remote_pages(0) GROUP BY c0",
                                     {bigint}, {bigint, bigint}, true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (parallel.input().work().peak_waiters < 2 && std::chrono::steady_clock::now() < deadline) {
            parallel.step();
            std::this_thread::yield();
        }
        require(parallel.input().work().peak_waiters == 2, "RemoteSource did not park two PipelineTasks");
        if (cancel) continue;
        // 每行一个连续编号，防止重复一页、漏掉另一页时总数仍然正确。
        const auto page = [](int index) {
            BigintColumn values(1024);
            for (int row = 0; row < 1024; ++row) values[row] = index * 1024 + row;
            return encode_projection({values}, values.size());
        };
        for (int batch = 0; batch < 3; ++batch) {
            while (!parallel.input().waiting() && std::chrono::steady_clock::now() < deadline) parallel.step();
            parallel.input().push(frame_serialized_pages({page(batch * 2), page(batch * 2 + 1)}), 2);
        }
        while (!parallel.input().waiting() && std::chrono::steady_clock::now() < deadline) parallel.step();
        parallel.input().finish();
        parallel.input().finish();
        bool finished = false;
        std::vector<bool> seen(6144);
        while (!finished && std::chrono::steady_clock::now() < deadline) {
            const auto status = parallel.step();
            if (status == Status::output) {
                const auto result = parallel.output();
                const auto& ids = std::get<BigintColumn>(result.columns.at(0));
                const auto& counts = std::get<BigintColumn>(result.columns.at(1));
                for (std::size_t row = 0; row < result.count; ++row) {
                    const auto id = ids.at(row).value();
                    require(counts.at(row) == 1 && !seen.at(id), "Parallel readers duplicated a row");
                    seen.at(id) = true;
                }
            }
            finished = status == Status::finished;
        }
        require(finished && parallel.input().work().pages == 6, "Parallel EOS did not drain");
        require(std::find(seen.begin(), seen.end(), false) == seen.end(), "Parallel readers lost a row");
    }
    // 四个读取者共享一页的展开额度。两张满页不能同时解码，封口早于最后一批读完也必须唤醒所有任务。
    query(connection, "SET threads = 4");
    {
        RemoteQueryPipeline bounded(connection, "SELECT count(*), count(c0) FROM xduckdb_remote_pages(0)",
                                    {bigint}, {bigint, bigint}, true);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (bounded.input().work().peak_waiters < 4 && std::chrono::steady_clock::now() < deadline) {
            bounded.step();
            std::this_thread::yield();
        }
        require(bounded.input().work().peak_waiters == 4, "RemoteSource did not use the configured thread count");
        const auto page = encode_projection({BigintColumn(max_page_positions)}, max_page_positions);
        bounded.input().push(frame_serialized_pages({page, page}), 2);
        bounded.input().finish();
        bool finished = false;
        std::size_t outputs = 0;
        while (!finished && std::chrono::steady_clock::now() < deadline) {
            const auto status = bounded.step();
            if (status == Status::output) {
                const auto result = bounded.output();
                require(result.count == 1 && std::get<BigintColumn>(result.columns.at(0)).at(0) == 2 * max_page_positions &&
                            std::get<BigintColumn>(result.columns.at(1)).at(0) == 0, "Parallel decode lost NULL rows");
                ++outputs;
            }
            finished = status == Status::finished;
        }
        require(finished && outputs == 1 && bounded.input().work().peak_readers == 1 &&
                    bounded.input().retained_page_bytes() == 0, "Parallel decode exceeded the shared page budget");
    }
    query(connection, "SET threads = 1");
}

void broadcast_scan_filter(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using xduckdb::engine::QueryPipeline;
    using xduckdb::iceberg::ColumnType;
    const auto bigint = BlockType::long_array;
    BigintScanPlan fragment;
    fragment.columns = {{17, ColumnType::bigint}, {18, ColumnType::bigint}};
    fragment.joins = {{{"probe", "", 2, {0}, {bigint, bigint}},
                       {"build", "2", 1, {0}, {bigint}, false, true}, {0, 1}}};
    auto& group = fragment.upstream_aggregation.emplace();
    group.input_layout = {bigint, bigint};
    group.partial = true;
    group.keys = {bigint};
    group.key_channels = {1};
    group.aggregates = {{GroupedAggregationPlan::Aggregate::Kind::count, std::nullopt, 0}};
    group.outputs = {{bigint, 0, {}}, {bigint, 1, {}}};
    const auto bound = JoinPipelinePlan::bind(fragment, true);
    require(bound && bound->probe_key == 1, "Broadcast key must map through the PARTIAL group projection");
    fragment.joins.front().kind = BigintJoinPlan::Kind::left;
    const auto outer = JoinPipelinePlan::bind(fragment, true);
    require(!outer || !outer->probe_key, "An outer join must preserve unmatched probe rows");
    fragment.upstream_aggregation.reset();
    fragment.joins.front().kind = BigintJoinPlan::Kind::inner;
    const auto direct = JoinPipelinePlan::bind(fragment, true);
    require(direct && direct->probe_key == 0 && !direct->materializes(1),
            "A direct broadcast probe must retain the streaming join");
    fragment.joins.push_back({{"middle", "", 2, {1}, {bigint, bigint}},
                              {"second", "3", 1, {0}, {bigint}, false, true}, {0, 1}});
    const auto materialized = JoinPipelinePlan::bind(fragment, true);
    require(materialized && materialized->probe_key == 0 && materialized->materializes(1) &&
            materialized->materializes(2), "The first direct broadcast must use the local BIGINT key");
    fragment.joins.front().right.broadcast = false;
    const auto partitioned = JoinPipelinePlan::bind(fragment, true);
    require(!partitioned || !partitioned->probe_key, "A partitioned input cannot filter the local scan");
    xduckdb::engine::BroadcastKeys collected;
    collected.append(BigintColumn(256, 7));
    require(collected.values() && collected.values()->size() == 256, "The broadcast budget must be inclusive");
    collected.append({9});
    collected.append({1});
    require(!collected.values(), "A later page cannot revive an incomplete broadcast set");
    {
        xduckdb::engine::BroadcastMask mask;
        require(mask.append({INT64_MIN, INT64_MAX, -1, 0, std::nullopt}) &&
                mask.append(BigintColumn(65531, 0)), "A full broadcast mask rejected a valid page");
        xduckdb::iceberg::ProjectedRows rows{{VarcharColumn{"a", "b", "c", "d", "e", "f", "g"},
            BigintColumn{INT64_MIN, std::nullopt, 1, INT64_MAX, -1, 0, 0}}, 7};
        mask.filter(rows, 1);
        require(rows.count == 5 && std::get<VarcharColumn>(rows.columns[0]) == VarcharColumn{"a", "d", "e", "f", "g"} &&
                std::get<BigintColumn>(rows.columns[1]) == BigintColumn{INT64_MIN, INT64_MAX, -1, 0, 0},
                "Broadcast mask changed probe multiplicity, sign or payload alignment");
        require(!mask.append({7}), "A broadcast mask cannot silently truncate a page");
    }

    query(connection, "SET threads = 2");
    for (const int count : {0, 4, 258, 65538}) {
        xduckdb::engine::RemotePageStream source(connection, {bigint}, 0, true, 0);
        QueryPipeline pipe(connection, "SELECT count(*) FROM xduckdb_remote_pages(0)");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!source.waiting() && std::chrono::steady_clock::now() < deadline) {
            pipe.step();
            std::this_thread::yield();
        }
        require(source.waiting() && source.collecting_broadcast_keys(), "Broadcast input did not request pages");
        if (count) {
            BigintColumn first(count / 2, 7);
            first[0] = std::nullopt;
            const BigintColumn second(count / 2, -2);
            source.push(frame_serialized_pages({encode_projection({first}, first.size()),
                                                encode_projection({second}, second.size())}), 2);
        }
        require(!source.completed_broadcast_keys(), "A partial broadcast cannot exclude probe keys");
        require(!source.completed_broadcast_mask(), "A partial mask must never exclude probe keys");
        source.finish();
        require(!source.collecting_broadcast_keys(), "A sealed stream must not delay the probe");
        bool finished = false;
        int outputs = 0;
        while (!finished && std::chrono::steady_clock::now() < deadline) {
            const auto state = pipe.step();
            if (state == QueryPipeline::Status::output) {
                const auto result = pipe.output({bigint});
                require(std::get<BigintColumn>(result.columns.at(0)) == BigintColumn{count},
                        "Broadcast collection changed the aggregate input");
                ++outputs;
            }
            finished = state == QueryPipeline::Status::finished;
            std::this_thread::yield();
        }
        require(finished && outputs == 1, "Broadcast collection did not terminate");
        auto keys = source.completed_broadcast_keys();
        if (count > 65536) {
            require(!keys && !source.completed_broadcast_mask(),
                    "A stream exceeding both budgets must not retain a partial filter");
        } else if (count > 256) {
            require(!keys, "An oversized broadcast must discard all collected keys");
            const auto mask = source.completed_broadcast_mask();
            require(mask != nullptr, "A complete medium-sized broadcast lost its mask");
            xduckdb::iceberg::ProjectedRows rows{{BigintColumn{7, 2, -2, 7, std::nullopt}}, 5};
            mask->filter(rows, 0);
            require(std::get<BigintColumn>(rows.columns[0]) == BigintColumn{7, -2, 7},
                    "Broadcast mask lost a match across pages");
        } else {
            require(keys.has_value(), "A fully consumed small broadcast lost its keys");
            require(!source.completed_broadcast_mask(), "Small broadcasts should use the exact filter");
            std::sort(keys->begin(), keys->end());
            require(count ? *keys == std::vector<std::int64_t>{-2, -2, 7} : keys->empty(),
                    "Broadcast collection lost keys or included NULL");
        }
    }
    query(connection, "SET threads = 1");
}

void streaming_join_with_final_having(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Op = ScalarExpression::Op;
    using Status = xduckdb::engine::QueryPipeline::Status;
    const auto bigint = BlockType::long_array;
    const auto text = BlockType::variable_width;
    const auto wide = BlockType::int128_array;

    BigintScanPlan fragment;
    fragment.joins = {{{"left", "1", 2, {0}, {bigint, bigint}},
                       {"right", "2", 1, {0}, {bigint}}, {0, 1}}};
    fragment.aggregate_join_right = true;
    auto& group = fragment.upstream_aggregation.emplace();
    group.input_layout = {bigint, text};
    group.keys = {bigint};
    group.key_channels = {0};
    group.aggregates = {{Kind::sum_decimal, ScalarExpression{Op::input, 1}, 38, wide}};
    group.outputs = {{bigint, 0, {}}};
    group.output_filter = ScalarExpression{Op::less, 0, {}, 0, {
        {Op::constant, 0, Int128{0, 30000}}, {Op::input, 1}}};

    require(!JoinPipelinePlan::bind(fragment, true), "Disabling FINAL must retain the existing Join input path");
    const auto plan = JoinPipelinePlan::bind(fragment, false, 0, true);
    require(plan && plan->aggregate_input && plan->aggregations == 1 &&
            plan->sources[1].layout == group.input_layout,
            "FINAL SUM and HAVING must bind on the Join right input");

    const auto state = [](std::uint64_t value) {
        DecimalSum sum;
        sum.add({0, value});
        return *sum.serialize(false);
    };
    const auto first = state(15000);
    const auto second = state(15001);
    const auto above = state(30001);
    const auto left = frame_serialized_pages({encode_projection(
        {BigintColumn{1, 1, 2, 3, std::nullopt}, BigintColumn{10, 11, 20, 30, 40}}, 5)});
    const auto right = frame_serialized_pages({
        encode_projection({BigintColumn{1, 2, 3, std::nullopt}, VarcharColumn{first, first, std::nullopt, above}}, 4),
        encode_projection({BigintColumn{1, 2}, VarcharColumn{second, first}}, 2)});
    JoinPipeline pipeline(connection, *plan);
    std::array<bool, 2> sent{};
    std::vector<std::int64_t> payloads;
    bool finished = false;
    for (int step = 0; step < 1000 && !finished; ++step) {
        const auto status = pipeline.step();
        finished = status == Status::finished;
        if (status == Status::output) {
            const auto output = pipeline.output();
            const auto& keys = std::get<BigintColumn>(output.columns[0]);
            const auto& values = std::get<BigintColumn>(output.columns[1]);
            for (std::size_t row = 0; row < output.count; ++row) {
                require(keys[row] == 1, "HAVING must discard NULL and sums at the strict bound");
                payloads.push_back(values[row].value());
            }
        }
        for (std::size_t channel = 0; channel < sent.size(); ++channel) {
            auto& source = pipeline.source(channel);
            if (!source.waiting()) continue;
            if (sent[channel]) source.finish();
            else if (channel == 0) source.push(left, 1);
            else source.push(right, 2);
            sent[channel] = true;
        }
    }
    std::sort(payloads.begin(), payloads.end());
    require(finished && payloads == std::vector<std::int64_t>{10, 11},
            "Join must preserve duplicate probe rows after merging both partial states");

    group.output_filter = ScalarExpression{Op::like};
    require(!JoinPipelinePlan::bind(fragment, true, 0, true),
            "An unsupported HAVING must retain the existing Join input path");
}

void scan_aggregation_pipeline(duckdb_connection connection)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using namespace xduckdb::task;
    using xduckdb::iceberg::ColumnType;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Op = ScalarExpression::Op;
    using Status = ScanAggregationPipeline::Status;
    const auto text = BlockType::variable_width;
    const auto bigint = BlockType::long_array;
    const auto wide = BlockType::int128_array;
    register_scan_aggregation_functions(connection);
    const std::filesystem::path path = "iceberg-scan-aggregation-fixture.parquet";
    query(connection, "COPY (SELECT w, k, DATE '1998-12-01' + d AS d FROM (VALUES "
        "('90000000000000000000000000000000000000'::DECIMAL(38,0), 'a', 0), "
        "('90000000000000000000000000000000000000'::DECIMAL(38,0), 'a', 0), "
        "(NULL, NULL, 0), (1, 'a', 1), (2, 'a', NULL)) t(w, k, d)) "
        "TO 'iceberg-scan-aggregation-fixture.parquet' (FORMAT parquet, FIELD_IDS {w: 17, k: 18, d: 19})");
    const auto size = std::filesystem::file_size(path);
    xduckdb::iceberg::Split split{path.string(), 0, size, size};
    split.record_count = 5;
    split.data_location = path.string();
    BigintScanPlan input;
    input.columns = {{17, ColumnType::decimal, false, 38, 0}, {18, ColumnType::varchar}, {19, ColumnType::date}};
    GroupedAggregationPlan group{};
    group.partial = true;
    group.input_layout = {wide, text, BlockType::int_array};
    group.keys = {text};
    group.key_channels = {1};
    group.aggregates = {
        {Kind::sum_decimal, ScalarExpression{Op::input, 0}, 38, wide},
        {Kind::avg_decimal, ScalarExpression{Op::input, 0}, 38, wide},
        {Kind::count, ScalarExpression{Op::input, 0}, 0},
        {Kind::count, std::nullopt, 0},
    };
    group.outputs = {{text, 0, {}}, {text, 1, {}}, {text, 2, {}}, {bigint, 3, {}}, {bigint, 4, {}}};
    group.filter = ScalarExpression{Op::less_equal, 0, {}, 0, {
        {Op::input, 2}, {Op::constant, 0, Int128{0, static_cast<std::uint64_t>(
            duckdb_to_date({1998, 12, 1}).days)}}}};
    input.grouped_aggregation = group;
    const auto plan = ScanAggregationPlan::bind(input);
    require(plan.has_value(), "Valid scan aggregation did not bind");
    const auto read = [&](const xduckdb::iceberg::Split& source, int repeats) {
        std::size_t groups = 0;
        bool done = false;
        DecimalSum expected;
        for (int i = 0; i < repeats; ++i) expected.add({4878909776184769953LL, 618659596260605952ULL});
        const auto sum = expected.serialize(false);
        const auto avg = expected.serialize(true);
        ScanAggregationPipeline pipeline(connection, source, input, {}, *plan);
        // Parquet I/O 由异步线程推进。检验有界等待及实际 EOS，不按 CPU 空转次数判超时。
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done && std::chrono::steady_clock::now() < deadline) {
            switch (pipeline.step()) {
                case Status::running: break;
                case Status::waiting:
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    break;
                case Status::finished: done = true; break;
                case Status::output: {
                    const auto rows = pipeline.output();
                    for (std::size_t row = 0; row < rows.count; ++row) {
                        const auto key = std::get<VarcharColumn>(rows.columns[0])[row];
                        const auto total = std::get<VarcharColumn>(rows.columns[1])[row];
                        const auto average = std::get<VarcharColumn>(rows.columns[2])[row];
                        const auto nonnull = std::get<BigintColumn>(rows.columns[3])[row];
                        const auto count = std::get<BigintColumn>(rows.columns[4])[row];
                        require(key ? (*key == "a" && total && *total == *sum && average && *average == *avg &&
                                        nonnull == repeats && count == repeats)
                                    : (!total && !average && nonnull == 0 && count == 1),
                                "Scan aggregation changed a filter, NULL or aggregate state");
                        ++groups;
                    }
                    break;
                }
            }
        }
        require(done, "Scan aggregation did not reach EOS within five seconds");
        require(groups == (source.length ? 2 : 0), "Scan aggregation output count mismatch");
        const auto metrics = pipeline.input_metrics();
        require(metrics.selected_rows == (source.length ? 5 : 0),
                "Scan aggregation must report physical rows before deletion and filtering");
        if (source.length) {
            require(metrics.compressed_bytes > 0 && metrics.read_ns > 0,
                    "Scan aggregation must report footer bytes and pipeline step time");
        }
    };
    read(split, 2);
    auto empty = split;
    empty.length = 0;
    read(empty, 0);

    const std::filesystem::path deletes = "iceberg-scan-aggregation-delete.parquet";
    query(connection, "COPY (SELECT 'iceberg-scan-aggregation-fixture.parquet' AS f, 0::BIGINT AS p) "
                      "TO 'iceberg-scan-aggregation-delete.parquet' "
                      "(FORMAT parquet, FIELD_IDS {f: 2147483546, p: 2147483545})");
    split.position_deletes.push_back({deletes.string(), std::filesystem::file_size(deletes), 1});
    read(split, 1);
    {
        BigintScanPlan filtered;
        filtered.columns = input.columns;
        const Int128 day{0, static_cast<std::uint64_t>(duckdb_to_date({1998, 12, 1}).days)};
        filtered.scan_constraints = {{2, false, {{day, day, true, true}}},
                                     {1, true, {{std::string("a"), std::string("a"), true, true}}}};
        filtered.scan_filter = ScalarExpression{Op::in, 0, {}, 0, {
            {Op::input, 1}, {Op::constant, 0, std::string("a")},
            {Op::constant, 0, std::string("a\0'", 3)}, {Op::constant}}};
        const auto bound = bind_parquet_filter(filtered);
        require(bound.has_value(), "Date and bytewise IN predicates did not bind");
        xduckdb::iceberg::ParquetScan scan(connection, split, filtered.columns, {}, {}, {}, &*bound);
        const auto rows = scan.next_columns(4096);
        require(rows && rows->count == 1 && !scan.next_columns(4096) && scan.input_metrics().selected_rows == 5,
                "Parquet filters must preserve delete positions, NULL semantics and split accounting");
        require(!xduckdb::iceberg::can_pair_scan(split), "Position deletes require their own file binding");
        auto projected = *bound;
        projected.output_channels = {2, 0, 2};
        xduckdb::iceberg::ParquetScan probe(connection, split, filtered.columns, {}, {}, {}, &projected);
        const auto batch = probe.next_columns(4096);
        require(batch && batch->count == 1 && batch->columns.size() == 3 &&
                std::get<Int32Column>(batch->columns[0]) == std::get<Int32Column>(batch->columns[2]) &&
                std::holds_alternative<Int128Column>(batch->columns[1]) && !probe.next_columns(4096),
                "Join projection must preserve filter-only columns, output order and duplicate channels");
        filtered.scan_filter->operation = Op::like;
        require(!bind_parquet_filter(filtered), "Unsupported predicates must retain the original scan path");
    }
    {
        ScanAggregationPipeline abandoned(connection, split, input, {}, *plan);
        abandoned.step();
    }
    query(connection, "SELECT 1");
    input.grouped_aggregation->aggregates[0].input = ScalarExpression{Op::multiply, 0, {}, 38,
        {{Op::input, 0}, {Op::input, 0}}};
    require(!ScanAggregationPlan::bind(input), "A potentially overflowing expression was bound into DuckDB");
    std::filesystem::remove(deletes);
    std::filesystem::remove(path);
}

void typed_projection(duckdb_connection connection)
{
    using xduckdb::iceberg::ColumnType;
    using xduckdb::iceberg::ParquetScan;
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    const std::filesystem::path path = "iceberg-typed-fixture.parquet";
    query(connection,
        "COPY (SELECT i::INTEGER AS n, (DATE '1970-01-01' + i::INTEGER) AS d, "
        "(i * 1.25)::DECIMAL(12,2) AS price, "
        "(i * 100000000000000000000)::DECIMAL(38,0) AS wide FROM range(-1, 2) t(i)) "
        "TO 'iceberg-typed-fixture.parquet' (FORMAT parquet, FIELD_IDS {n: 17, d: 18, price: 19, wide: 20})");
    const auto size = std::filesystem::file_size(path);
    const xduckdb::iceberg::Split split{path.string(), 0, size, size};
    ParquetScan scan(connection, split, {{17, ColumnType::integer}, {18, ColumnType::date},
                                        {19, ColumnType::decimal, false, 12, 2},
                                        {20, ColumnType::decimal, false, 38, 0}});
    const auto page = scan.next_projection(1024);
    const Int32Column ints{-1, 0, 1};
    const BigintColumn prices{-125, 0, 125};
    const Int128Column wide{Int128{-6, 10680464442257309696ULL}, Int128{0, 0},
                            Int128{5, 7766279631452241920ULL}};
    require(page && page->rows == 3 && page->bytes == encode_projection({ints, ints, prices, wide}, 3)
            && !scan.next_projection(1024), "Typed Parquet projection changed a date or unscaled decimal");
    try {
        ParquetScan invalid(connection, split, {{19, ColumnType::decimal, false, 12, 3}});
        throw std::runtime_error("A different Parquet decimal scale was accepted");
    } catch (const std::invalid_argument&) {
    }

    const std::string date_comparison_fragment = R"({
        "id":"1","partitionedSources":["17"],"languageFunctions":{},
        "outputPartitioningScheme":{
            "outputLayout":[{"type":"bigint","name":"id"}],"replicateNullsAndAny":false,
            "partitioning":{"handle":{"scaleWriters":false,"connectorHandle":
                {"partitioning":"SINGLE","function":"SINGLE"}},"arguments":[]}},
        "root":{"@type":"filter","id":"18","predicate":{"@type":"call",
            "function":{"catalogHandle":"system:normal:system","functionKind":"SCALAR",
                "functionId":"$operator$less_than<t:orderable>(t,t):boolean",
                "signature":{"name":{"catalogName":"system","schemaName":"builtin",
                    "functionName":"$operator$less_than"},"returnType":"boolean","argumentTypes":["date","date"]}},
            "arguments":[{"@type":"reference","type":"date","name":"earlier"},
                         {"@type":"reference","type":"date","name":"later"}]},
            "source":{"@type":"tableScan","id":"17","updateTarget":false,
                "outputSymbols":[{"type":"bigint","name":"id"},{"type":"date","name":"earlier"},
                                 {"type":"date","name":"later"}],
                "table":{"catalogHandle":"lake:normal:example","connectorHandle":{
                    "tableType":"DATA","formatVersion":2,"enforcedPredicate":{"columnDomains":[]},
                    "unenforcedPredicate":{"columnDomains":[]}}},
                "assignments":{
                    "6|bigint|id":{"type":"bigint","baseType":"bigint","path":[],
                        "baseColumnIdentity":{"id":17,"typeCategory":"PRIMITIVE"}},
                    "4|date|earlier":{"type":"date","baseType":"date","path":[],
                        "baseColumnIdentity":{"id":18,"typeCategory":"PRIMITIVE"}},
                    "4|date|later":{"type":"date","baseType":"date","path":[],
                        "baseColumnIdentity":{"id":19,"typeCategory":"PRIMITIVE"}}}}}
    })";
    const auto compared = decode_bigint_scan_plan(date_comparison_fragment, "lake:normal:example");
    require(compared.predicate && compared.columns.size() == 1 && !compared.scan_filter,
            "Typed DATE comparison must bind to the Parquet scan without projecting its input columns");

    const std::filesystem::path comparison_path = "iceberg-date-comparison.parquet";
    query(connection,
        "COPY (SELECT * FROM (VALUES "
        "(1::BIGINT, DATE '1969-12-31', DATE '1970-01-01'), "
        "(2::BIGINT, DATE '1970-01-01', DATE '1970-01-01'), "
        "(3::BIGINT, DATE '1970-01-02', DATE '1970-01-01'), "
        "(4::BIGINT, NULL, DATE '1970-01-01'), "
        "(5::BIGINT, DATE '1970-01-01', NULL)) t(id, first_date, last_date)) "
        "TO 'iceberg-date-comparison.parquet' (FORMAT parquet, FIELD_IDS {id: 17, first_date: 18, last_date: 19})");
    const auto comparison_bytes = std::filesystem::file_size(comparison_path);
    ParquetScan comparison(connection, {comparison_path.string(), 0, comparison_bytes, comparison_bytes},
                           compared.columns, compared.predicate);
    const auto compared_page = comparison.next();
    require(compared_page == BigintPage{BigintColumn{1}} && !comparison.next(),
            "DuckDB DATE comparison must preserve pre-epoch ordering and SQL NULL semantics");
    require(comparison.input_metrics().selected_rows == 5 &&
            comparison.input_metrics().processed_rows == 1 &&
            comparison.input_metrics().processed_bytes == 9,
            "Processed input must reflect the Page returned after predicate filtering");
    std::filesystem::remove(comparison_path);

    const auto update = R"json({
        "extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
        "outputIds":{"@type":"pipelined","version":1,"type":"PARTITIONED","noMoreBufferIds":true,"buffers":{"0":0,"1":1}},
        "fragment":{"id":"1","partitionedSources":["17"],"languageFunctions":{},
            "outputPartitioningScheme":{"outputLayout":[{"type":"date","name":"d"},{"type":"decimal(12,2)","name":"price"}],
                "replicateNullsAndAny":false,"bucketToPartition":[0,1],
                "partitioning":{"handle":{"scaleWriters":false,"connectorHandle":{"partitioning":"FIXED","function":"HASH"}},
                    "arguments":[{"expression":{"@type":"reference","type":"decimal(12,2)","name":"price"}},
                                 {"expression":{"@type":"reference","type":"date","name":"d"}}]}},
            "root":{"@type":"tableScan","id":"17","updateTarget":false,
                "outputSymbols":[{"type":"date","name":"d"},{"type":"decimal(12,2)","name":"price"}],
                "table":{"catalogHandle":"lake:normal:example","connectorHandle":{
                    "tableType":"DATA","formatVersion":2,"enforcedPredicate":{"columnDomains":[]},
                    "unenforcedPredicate":{"columnDomains":[]}}},
                "assignments":{"4|date|d":{"type":"date","baseType":"date","path":[],
                                            "baseColumnIdentity":{"id":18,"typeCategory":"PRIMITIVE"}},
                    "13|decimal(12,2)|price":{"type":"decimal(12,2)","baseType":"decimal(12,2)","path":[],
                                            "baseColumnIdentity":{"id":19,"typeCategory":"PRIMITIVE"}}}}},
        "splitAssignments":[{"planNodeId":"17","noMoreSplits":true,"splits":[{"sequenceId":1,"planNodeId":"17",
            "split":{"catalogHandle":"lake:normal:example","connectorSplit":{
                "fileFormat":"PARQUET","deletes":[],"partitionValues":[],"start":0,"path":")json" +
        std::filesystem::absolute(path).string() + R"(","fileSize":)" + std::to_string(size) +
        R"(,"length":)" + std::to_string(size) + "}}}]}]}";
    xduckdb::task::ScanTask task(connection, "lake:normal:example", ".", update, 2048);
    using xduckdb::task::ScanState;
    for (int step = 0; task.state() != ScanState::draining && step < 10; ++step) {
        require(task.step() != ScanState::failed, "Composite HASH scan failed");
    }
    require(task.state() == ScanState::draining, "Composite HASH scan did not complete");
    const std::vector<ProjectionColumn> input{ints, prices};
    for (std::uint32_t partition = 0; partition < 2; ++partition) {
        Int32Column expected_dates;
        BigintColumn expected_prices;
        for (std::size_t row = 0; row < ints.size(); ++row) {
            if (xduckdb::exchange::hash_partition(input, row, {1, 0}, {0, 1}) == partition) {
                expected_dates.push_back(ints[row]);
                expected_prices.push_back(prices[row]);
            }
        }
        auto result = task.results(partition, 0, 2048);
        const auto expected = expected_dates.empty() ? std::vector<std::string>{} :
            std::vector<std::string>{encode_projection({expected_dates, expected_prices}, expected_dates.size())};
        require(result.pages == expected, "Composite HASH changed the partition or typed payload");
        require(task.results(partition, result.next_token, 2048).complete, "Composite HASH output did not reach EOS");
        task.finish_results(partition);
    }
    require(task.state() == ScanState::finished, "Composite HASH did not release its output buffers");
    std::filesystem::remove(path);
}

void ordered_projection(duckdb_database database)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::task::OrderedProjection;
    using Mode = RemoteProjectionPlan::Mode;
    const auto page = [](const VarcharColumn& keys, const BigintColumn& values) {
        return encode_projection({keys, values}, keys.size());
    };
    const RemoteProjectionPlan plan{Mode::sort, {"2"}, {BlockType::variable_width, BlockType::long_array},
                                    {{0, false, true}, {1, true, false}}, {1, 0}};
    OrderedProjection sorter(plan, database);
    sorter.append("left", page({"b", std::nullopt, "a", "b"}, {1, 0, 2, 3}));
    const auto sorted = sorter.next(1024);
    require(sorted && sorted->bytes == encode_projection({BigintColumn{0, 2, 3, 1},
            VarcharColumn{std::nullopt, "a", "b", "b"}}, 4),
            "Mixed-type local sort changed NULL ordering, key directions or output channels");
    require(!sorter.next(1024), "Sort emitted duplicate rows after EOS");

    auto merge_plan = plan;
    merge_plan.mode = Mode::merge;
    OrderedProjection merge(merge_plan);
    merge.add_source("left");
    merge.add_source("right");
    merge.append("left", page({std::nullopt, "a"}, {0, 4}));
    require(!merge.next(1024), "Merge produced a row before every stream supplied a head or EOS");
    merge.append("right", page({"a", "b"}, {3, 2}));
    merge.finish("right");
    const auto prefix = merge.next(1024);
    require(prefix && prefix->bytes == encode_projection({BigintColumn{0, 4}, VarcharColumn{std::nullopt, "a"}}, 2),
            "Merge failed before a page boundary");
    require(merge.needs_input("left") && !merge.needs_input("right"), "Merge requested buffered input");
    merge.append("left", page({"b"}, {1}));
    merge.finish("left");
    const auto suffix = merge.next(1024);
    require(suffix && suffix->bytes == encode_projection({BigintColumn{3, 2, 1}, VarcharColumn{"a", "b", "b"}}, 3),
            "Merge changed order across page boundaries");
    require(!merge.next(1024), "Merge did not reach EOS");

    auto top_plan = plan;
    top_plan.mode = Mode::top_n;
    top_plan.top_count = 4;
    OrderedProjection top(top_plan);
    top.append("left", page({"z", "b", "c", std::nullopt}, {10, 2, 3, 0}));
    top.append("right", page({"b", "a", "a", std::nullopt}, {8, 4, 4, 1}));
    const auto top_rows = top.next(1024);
    require(top_rows && top_rows->bytes == encode_projection({BigintColumn{1, 0, 4, 4},
            VarcharColumn{std::nullopt, std::nullopt, "a", "a"}}, 4),
            "TopN changed NULL order, lost a duplicate or retained an evicted row");
    require(!top.next(1024), "TopN did not reach EOS");

    top_plan.top_count = 0;
    OrderedProjection empty_top(top_plan);
    empty_top.append("left", page({"z"}, {10}));
    require(!empty_top.next(1024), "Zero-count TopN emitted a row");
}

void external_grouped_aggregation(duckdb_database database)
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::task::GroupedAggregation;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Op = ScalarExpression::Op;
    const auto bigint = BlockType::long_array;
    const auto varchar = BlockType::variable_width;
    const GroupedAggregationPlan final{false, {bigint, bigint}, {bigint}, {0},
        {{Kind::sum_bigint, ScalarExpression{Op::input, 1}, 0}},
        {{bigint, 0, {}}, {bigint, 1, {}}}};
    GroupedAggregation aggregate(final, database);
    constexpr std::int64_t groups = 80000;
    for (std::int64_t first = 0; first < groups; first += 1000) {
        BigintColumn keys;
        for (std::int64_t key = first; key < first + 1000; ++key) keys.push_back(key);
        aggregate.add({{std::move(keys), BigintColumn(1000, 4)}, 1000});
    }
    // 新输入混合已经进入哈希表的键、溢写后的键以及 NULL。
    aggregate.add({{BigintColumn{0, groups - 1, 0, std::nullopt},
                    BigintColumn{-1, 2, std::nullopt, std::nullopt}}, 4});
    std::vector<bool> seen(groups);
    bool seen_null = false;
    while (const auto page = aggregate.next(4096)) {
        const auto& keys = std::get<BigintColumn>(page->columns[0]);
        const auto& values = std::get<BigintColumn>(page->columns[1]);
        for (std::size_t row = 0; row < page->count; ++row) {
            if (!keys[row]) {
                require(!seen_null && !values[row], "External aggregation changed NULL group semantics");
                seen_null = true;
                continue;
            }
            const auto key = *keys[row];
            require(key >= 0 && key < groups && !seen[key], "External aggregation repeated a group");
            require(values[row] == (key == 0 ? 3 : key == groups - 1 ? 6 : 4),
                    "External aggregation changed merged BIGINT state");
            seen[key] = true;
        }
    }
    require(seen_null && std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }),
            "External aggregation lost groups");

    GroupedAggregation overflow(final, database);
    for (std::int64_t first = 0; first < groups; first += 1000) {
        BigintColumn keys;
        for (std::int64_t key = first; key < first + 1000; ++key) keys.push_back(key);
        overflow.add({{std::move(keys), BigintColumn(1000, std::nullopt)}, 1000});
    }
    const auto key = groups - 1;
    overflow.add({{BigintColumn{key, key, key}, BigintColumn{INT64_MAX, 1, -1}}, 3});
    try {
        while (overflow.next(4096)) {}
        throw std::runtime_error("External aggregation reordered an overflowing partial state");
    } catch (const std::overflow_error&) {
    }

    auto no_aggregates = final;
    no_aggregates.input_layout = {varchar};
    no_aggregates.keys = {varchar};
    no_aggregates.aggregates.clear();
    no_aggregates.outputs = {{varchar, 0, {}}};
    GroupedAggregation distinct(no_aggregates, database);
    distinct.add({{VarcharColumn{"a", "b", "long-value", "long-value", "b", ""}}, 6});
    std::vector<std::string> strings;
    while (const auto page = distinct.next(72)) {
        for (const auto value : std::get<VarcharColumn>(page->columns.front())) strings.emplace_back(*value);
    }
    std::sort(strings.begin(), strings.end());
    require(strings == std::vector<std::string>{"", "a", "b", "long-value"},
            "Grouped projection lost a variable-width key at an output page boundary");

    const auto boolean = BlockType::bit_array;
    const auto wide = BlockType::int128_array;
    const GroupedAggregationPlan hash{false, {bigint, varchar, bigint, boolean}, {bigint, varchar}, {0, 1},
        {{Kind::sum_decimal, ScalarExpression{Op::input, 2}, 38, wide, true},
         {Kind::avg_decimal, ScalarExpression{Op::input, 2}, 18, bigint, true},
         {Kind::count, ScalarExpression{Op::input, 2}, 0},
         {Kind::bool_or, ScalarExpression{Op::input, 3}, 0, boolean}},
        {{bigint, 0, {}}, {varchar, 1, {}}, {wide, 2, {}}, {bigint, 3, {}},
         {bigint, 4, {}}, {boolean, 5, {}}}, {}, {}, {}, {}, true};
    GroupedAggregation hashed(hash, database);
    const std::string_view embedded_zero("a\0b", 3);
    for (std::int64_t first = 0; first < groups; first += 1000) {
        BigintColumn keys;
        for (std::int64_t id = first; id < first + 1000; ++id) keys.push_back(id);
        hashed.add({{std::move(keys), VarcharColumn(1000, embedded_zero),
                    BigintColumn(1000, 4), BooleanColumn(1000, false)}, 1000});
    }
    hashed.add({{BigintColumn{0, 0, 0, groups - 1, std::nullopt, std::nullopt},
                 VarcharColumn{embedded_zero, embedded_zero, "", embedded_zero, std::nullopt, std::nullopt},
                 BigintColumn{-7, std::nullopt, std::nullopt, 8, std::nullopt, std::nullopt},
                 BooleanColumn{true, std::nullopt, std::nullopt, true, std::nullopt, std::nullopt}}, 6});
    std::fill(seen.begin(), seen.end(), false);
    seen_null = false;
    bool seen_empty = false;
    while (const auto page = hashed.next(4096)) {
        for (std::size_t row = 0; row < page->count; ++row) {
            const auto id = std::get<BigintColumn>(page->columns[0])[row];
            const auto label = std::get<VarcharColumn>(page->columns[1])[row];
            const auto sum = numeric_value(page->columns[2], row);
            const auto average = std::get<BigintColumn>(page->columns[3])[row];
            const auto count = std::get<BigintColumn>(page->columns[4])[row];
            const auto flag = std::get<BooleanColumn>(page->columns[5])[row];
            if (!id || label == "") {
                auto& observed = id ? seen_empty : seen_null;
                require(!observed && !sum && !average && count == 0 && !flag,
                        "Hash aggregation must retain all-NULL groups");
                require(id ? *id == 0 : !label, "Hash aggregation combined NULL and empty keys");
                observed = true;
                continue;
            }
            require(*id >= 0 && *id < groups && !seen[*id] && label == embedded_zero,
                    "Hash aggregation changed a composite key");
            const auto expected = *id == 0 ? -3 : *id == groups - 1 ? 12 : 4;
            require(sum && xduckdb::engine::narrow_numeric(*sum) == expected, "Hash aggregation lost a DECIMAL sum");
            require(average == (*id == 0 ? -2 : *id == groups - 1 ? 6 : 4),
                    "Hash aggregation changed DECIMAL AVG rounding");
            const bool updated = *id == 0 || *id == groups - 1;
            require(count == (updated ? 2 : 1) && flag == updated, "Hash aggregation lost COUNT or BOOL_OR state");
            seen[*id] = true;
        }
    }
    require(seen_null && seen_empty && std::all_of(seen.begin(), seen.end(), [](bool value) { return value; }),
            "Hash aggregation lost groups across the memory threshold");
}

void decimal_sum_states()
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::task::DecimalSum;
    const DecimalPartialPlan plan{{ScalarExpression::Op::input}, {}, {}};
    DecimalSum first;
    DecimalSum second;
    DecimalSum merged;
    first.add(plan, {{BigintColumn{-123, std::nullopt, 11}}, 3});
    second.add(plan, {{BigintColumn{114}}, 1});
    merged.merge(first.finish(true));
    merged.merge(DecimalSum{}.finish(true));
    merged.merge(second.finish(true));
    require(merged.finish(false) == encode_projection({Int128Column{Int128{0, 2}}}, 1),
            "DECIMAL SUM merge must preserve signs and skip NULL states");
    require(DecimalSum{}.finish(false) == encode_projection({Int128Column{std::nullopt}}, 1),
            "An empty DECIMAL SUM final result must be NULL");
    DecimalSum overflow;
    const Int128 large{5421010862427522170LL, 687399551400673279ULL};
    overflow.add(plan, {{Int128Column{large, large}}, 2});
    try {
        overflow.finish(false);
        throw std::runtime_error("A DECIMAL(38) overflow was accepted");
    } catch (const std::overflow_error&) {
    }
    try {
        merged.merge(encode_projection({VarcharColumn{"short"}}, 1));
        throw std::runtime_error("A malformed DECIMAL partial state was accepted");
    } catch (const std::invalid_argument&) {
    }
    const auto average = overflow.value(true, 38);
    require(average && average->high == large.high && average->low == large.low,
            "DECIMAL AVG lost the 128-bit carry");
    DecimalSum negative;
    negative.add(Int128{-1, static_cast<std::uint64_t>(-1)});
    negative.add(Int128{-1, static_cast<std::uint64_t>(-2)});
    const auto rounded = negative.value(true, 12);
    require(rounded && xduckdb::engine::narrow_numeric(*rounded) == -2,
            "DECIMAL AVG must round negative ties away from zero");
}

void scalar_expressions_and_grouped_bigint_sum()
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::engine::evaluate_numeric;
    using xduckdb::task::GroupedAggregation;
    using xduckdb::engine::narrow_numeric;
    using Op = ScalarExpression::Op;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;

    const ScalarExpression input{Op::input, 0};
    const ScalarExpression one{Op::constant, 0, Int128{0, 1}};
    const ScalarExpression zero{Op::constant, 0, Int128{0, 0}};
    const ScalarExpression is_priority{Op::in, 0, {}, 0,
        {input, {Op::constant, 0, std::string("1-URGENT")}, {Op::constant}}};
    const ScalarExpression conditional{Op::searched_case, 0, {}, 0, {is_priority, one, zero}};
    const ProjectionPage columns{VarcharColumn{"1-URGENT", "other", std::nullopt}};
    require(narrow_numeric(*evaluate_numeric(is_priority, columns, 0)) == 1 &&
            !evaluate_numeric(is_priority, columns, 1) && !evaluate_numeric(is_priority, columns, 2),
            "Trino IN must distinguish a match from unknown");
    require(narrow_numeric(*evaluate_numeric(conditional, columns, 0)) == 1 &&
            narrow_numeric(*evaluate_numeric(conditional, columns, 1)) == 0,
            "Trino CASE must take ELSE when WHEN is unknown");
    const ScalarExpression unselected{Op::input, 100};
    const ScalarExpression lazy{Op::searched_case, 0, {}, 0, {one, one, unselected}};
    require(narrow_numeric(*evaluate_numeric(lazy, columns, 2)) == 1,
            "Trino CASE must evaluate only the selected branch");

    // 原版 Trino SortedRangeSet 的字典编码。四个边界是 MAIL、MAIL、SHIP、SHIP。
    const auto dictionary = decode_variable_block(
        "CgAAAERJQ1RJT05BUlkEAAAADgAAAFZBUklBQkxFX1dJRFRIAgAAAAACAAAABAAAAAgAAABNQUlMU0hJUAAAAAAAAAAAAQAAAAEAAAA=", 4);
    require(dictionary == std::vector<std::optional<std::string>>{"MAIL", "MAIL", "SHIP", "SHIP"},
            "Dictionary decoding changed the Trino range endpoints");
    const ScanDomain domain{0, false, {{std::string("1-URGENT"), std::string("1-URGENT"), true, true}}};
    require(xduckdb::engine::matches_scan({}, {domain}, columns, 0) &&
            !xduckdb::engine::matches_scan({}, {domain}, columns, 1) &&
            !xduckdb::engine::matches_scan({}, {domain}, columns, 2),
            "String range constraints must reject non-matches and NULL");

    const std::vector<BlockType> layout{BlockType::variable_width, BlockType::long_array};
    const GroupedAggregationPlan partial{true, layout, {BlockType::variable_width}, {0},
        {{Kind::sum_bigint, ScalarExpression{Op::input, 1}, 0}},
        {{BlockType::variable_width, 0, {}}, {BlockType::long_array, 1, {}}}};
    auto final = partial;
    final.partial = false;
    GroupedAggregation first(partial);
    GroupedAggregation second(partial);
    GroupedAggregation result(final);
    first.add({{VarcharColumn{"total", "null"}, BigintColumn{7, std::nullopt}}, 2});
    second.add({{VarcharColumn{"total", "null"}, BigintColumn{-3, std::nullopt}}, 2});
    for (auto* phase : {&first, &second}) {
        while (const auto page = phase->next(1024)) {
            result.merge(encode_projection(page->columns, page->count));
        }
    }
    const auto values = result.next(1024);
    require(values && values->count == 2, "Grouped BIGINT SUM lost an all-NULL group");
    const auto& keys = std::get<VarcharColumn>(values->columns[0]);
    const auto& sums = std::get<BigintColumn>(values->columns[1]);
    for (std::size_t row = 0; row < values->count; ++row) {
        require(keys[row] == "total" ? sums[row] == 4 : keys[row] == "null" && !sums[row],
                "Grouped BIGINT SUM changed NULL or merge semantics");
    }
    GroupedAggregation overflow(final);
    const auto page = encode_projection({VarcharColumn{"key", "key"}, BigintColumn{INT64_MAX, 1}}, 2);
    try {
        overflow.merge(page);
        throw std::runtime_error("Grouped BIGINT SUM accepted an overflowing partial state");
    } catch (const std::overflow_error&) {
    }

    const ScalarExpression year{Op::year, 0, {}, 0, {input}};
    const ProjectionPage dates{Int32Column{-1, 0, 11016, std::nullopt}};
    const std::vector<std::int64_t> expected_years{1969, 1970, 2000};
    for (std::size_t row = 0; row < expected_years.size(); ++row) {
        require(narrow_numeric(evaluate_numeric(year, dates, row).value()) == expected_years[row],
                "Trino year(DATE) changed the calendar year");
    }
    require(!evaluate_numeric(year, dates, 3), "Trino year(DATE) must preserve NULL");
}

void decimal_extrema()
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::task::GroupedAggregation;
    using Kind = GroupedAggregationPlan::Aggregate::Kind;
    using Op = ScalarExpression::Op;
    const auto wide = BlockType::int128_array;
    const GroupedAggregationPlan partial{true, {wide}, {}, {},
        {{Kind::min, ScalarExpression{Op::input, 0}, 0, wide}, {Kind::max, ScalarExpression{Op::input, 0}, 0, wide}},
        {{wide, 0, {}}, {wide, 1, {}}}};
    auto final = partial;
    final.partial = false;
    final.input_layout = {wide, wide};
    final.aggregates[1].input->channel = 1;
    GroupedAggregation first(partial);
    GroupedAggregation second(partial);
    GroupedAggregation empty(partial);
    GroupedAggregation result(final);
    const Int128 smallest{-2, UINT64_MAX};
    const Int128 largest{1, 9};
    first.add({{Int128Column{smallest, Int128{-1, 0}, std::nullopt}}, 3});
    second.add({{Int128Column{Int128{1, 0}, largest}}, 2});
    for (auto* phase : {&empty, &first, &second}) {
        const auto rows = phase->next(1024);
        require(rows && rows->count == 1, "An empty global MIN/MAX must emit nullable states");
        result.merge(encode_projection(rows->columns, rows->count));
        require(!phase->next(1024), "Global MIN/MAX must emit exactly one row");
    }
    const auto rows = result.next(1024);
    require(rows && encode_projection(rows->columns, rows->count) ==
        encode_projection({Int128Column{smallest}, Int128Column{largest}}, 1),
        "Trino DECIMAL MIN/MAX changed sign, wide values, or NULL merge semantics");

    final.keys = {BlockType::long_array};
    final.key_channels = {0};
    final.input_layout = {BlockType::long_array, wide, wide};
    final.aggregates[0].input->channel = 1;
    final.aggregates[1].input->channel = 2;
    final.outputs = {{BlockType::long_array, 0, {}}};
    final.output_filter = ScalarExpression{Op::less, 0, {},
        0, {{Op::constant, 0, Int128{0, 0}}, {Op::input, 2}}};
    GroupedAggregation filtered(final);
    filtered.merge(encode_projection({BigintColumn{1, 2, 3}, Int128Column{smallest, smallest, std::nullopt},
        Int128Column{largest, smallest, std::nullopt}}, 3));
    const auto selected = filtered.next(1024);
    require(selected && selected->count == 1 && std::get<BigintColumn>(selected->columns[0]) == BigintColumn{1},
            "HAVING must use finalized values before projection and discard FALSE and NULL");
    require(!filtered.next(1024), "HAVING emitted duplicate groups at EOS");

    auto single = partial;
    single.partial = false;
    single.raw_input = true;
    GroupedAggregation constants(single);
    constants.add_constants({{std::monostate{}}, {smallest}, {largest}});
    const auto extrema = constants.next(1024);
    require(extrema && extrema->count == 1 && encode_projection(extrema->columns, extrema->count) ==
        encode_projection({Int128Column{smallest}, Int128Column{largest}}, 1),
        "SINGLE aggregation over Values must read raw inputs and emit final values");
}

void bigint_extrema_arguments()
{
    using namespace xduckdb::protocol;
    using xduckdb::engine::evaluate_numeric;
    using xduckdb::engine::narrow_numeric;
    using xduckdb::plan::ScalarExpression;
    using Op = ScalarExpression::Op;

    const ProjectionPage columns{BigintColumn{4, std::nullopt, 4, std::nullopt},
        BigintColumn{-2, 8, std::nullopt, INT64_MIN}, BigintColumn{1, 1, 1, 1}};
    const ScalarExpression difference{Op::subtract_bigint, 0, {}, 0, {{Op::input, 1}, {Op::input, 2}}};
    for (const auto operation : {Op::least, Op::greatest}) {
        const ScalarExpression extrema{operation, 0, {}, 0, {{Op::input, 0}, difference}};
        const auto expected = operation == Op::least ? -3 : 4;
        require(narrow_numeric(evaluate_numeric(extrema, columns, 0).value()) == expected,
                "BIGINT extrema returned the wrong value");
        require(!evaluate_numeric(extrema, columns, 1) && !evaluate_numeric(extrema, columns, 2),
                "BIGINT extrema must propagate NULL from either argument");
        try {
            evaluate_numeric(extrema, columns, 3);
            throw std::runtime_error("BIGINT extrema skipped an overflowing argument after NULL");
        } catch (const std::overflow_error&) {
        }
    }
}

void scalar_like_and_decimal_division()
{
    using namespace xduckdb::protocol;
    using namespace xduckdb::plan;
    using xduckdb::engine::evaluate_numeric;
    using xduckdb::engine::narrow_numeric;
    using Op = ScalarExpression::Op;
    ScalarExpression like{Op::like, 0, std::string("PROMO_\\%%"), 0, {{Op::input, 0}}};
    like.escape = '\\';
    const ProjectionPage labels{VarcharColumn{"PROMO中%tail", "PROMO中国%tail", "PROMO%tail", std::nullopt}};
    require(narrow_numeric(evaluate_numeric(like, labels, 0).value()) == 1 &&
            narrow_numeric(evaluate_numeric(like, labels, 1).value()) == 0 &&
            narrow_numeric(evaluate_numeric(like, labels, 2).value()) == 0 &&
            !evaluate_numeric(like, labels, 3), "LIKE must match one Unicode character, escaped percent, and NULL");

    ScalarExpression divide{Op::divide_decimal, 0, {}, 38, {{Op::input, 0}, {Op::input, 1}}};
    const ProjectionPage small{BigintColumn{5, -5, 3, 0}, BigintColumn{2, 2, -2, 0}};
    const std::vector<std::int64_t> expected{3, -3, -2};
    for (std::size_t row = 0; row < expected.size(); ++row) {
        require(narrow_numeric(evaluate_numeric(divide, small, row).value()) == expected[row],
                "Trino DECIMAL division must round ties away from zero");
    }
    try {
        evaluate_numeric(divide, small, 3);
        throw std::runtime_error("DECIMAL division accepted a zero divisor");
    } catch (const std::domain_error&) {
    }
    const Int128 large{5421010862427522170LL, 687399551400673279ULL};
    divide.left_shift = 6;
    {
        using namespace xduckdb::engine::decimal;
        const auto limit = bits(large) + 1;
        require(fits_decimal(large, 38) && fits_decimal(from_bits(1 - limit), 38) &&
                    !fits_decimal(from_bits(limit), 38) && !fits_decimal(from_bits(0 - limit), 38),
                "DECIMAL precision must enforce both signed boundaries");
        try {
            fits_decimal(large, 39);
            throw std::runtime_error("An invalid precision indexed the decimal power table");
        } catch (const std::overflow_error&) {
        }
    }
    const ProjectionPage wide{Int128Column{large}, Int128Column{large}};
    require(narrow_numeric(evaluate_numeric(divide, wide, 0).value()) == 1000000,
            "DECIMAL dividend scaling must retain a result even when the intermediate exceeds 128 bits");
    const ProjectionPage large_remainder{Int128Column{Int128{large.high, large.low - 1}}, Int128Column{large}};
    require(narrow_numeric(evaluate_numeric(divide, large_remainder, 0).value()) == 1000000,
            "DECIMAL division must rescale a high remainder and round correctly");
    divide.precision = 6;
    try {
        evaluate_numeric(divide, large_remainder, 0);
        throw std::runtime_error("DECIMAL division accepted a rounding overflow");
    } catch (const std::overflow_error&) {
    }

    ScalarExpression multiply{Op::multiply, 0, {}, 7, {{Op::input, 0}, {Op::input, 1}}};
    multiply.reduce_scale = 1;
    const ProjectionPage factors{BigintColumn{-5, 5, 4, std::nullopt}, BigintColumn{3, 3, 1, 1}};
    require(narrow_numeric(evaluate_numeric(multiply, factors, 0).value()) == -2 &&
            narrow_numeric(evaluate_numeric(multiply, factors, 1).value()) == 2 &&
            narrow_numeric(evaluate_numeric(multiply, factors, 2).value()) == 0 &&
            !evaluate_numeric(multiply, factors, 3), "DECIMAL multiplication must round after scaling and preserve NULL");
    ScalarExpression cast{Op::cast, 0, {}, 7, {{Op::input, 0}}};
    cast.left_shift = 4;
    require(narrow_numeric(evaluate_numeric(cast, factors, 0).value()) == -50000,
            "DECIMAL cast must multiply by the requested scale");
    cast.left_shift = 0;
    cast.reduce_scale = 1;
    require(narrow_numeric(evaluate_numeric(cast, factors, 0).value()) == -1 &&
            narrow_numeric(evaluate_numeric(cast, factors, 1).value()) == 1,
            "DECIMAL cast must round half away from zero");
}

void parquet(duckdb_connection connection)
{
    using xduckdb::iceberg::ColumnType;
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
    const xduckdb::iceberg::Split whole{path.string(), 0, length, length};
    xduckdb::iceberg::ParquetInputMetrics whole_metrics;
    {
        xduckdb::iceberg::ParquetScan metrics_scan(connection, whole, {{17, ColumnType::bigint}});
        whole_metrics = metrics_scan.input_metrics();
        require(whole_metrics.compressed_bytes > 0,
                "Whole-file scan must report selected column chunk bytes");
        require(whole_metrics.selected_rows == 10000,
                "Physical positions must sum rows across every selected row group");
        while (metrics_scan.next()) {
        }
        const auto completed_metrics = metrics_scan.input_metrics();
        require(completed_metrics.read_ns > 0,
                "Parquet chunk fetches must accumulate independent read timing");
        require(completed_metrics.processed_rows == 10000 && completed_metrics.processed_bytes == 10000 * 9,
                "Processed input must count actual Source Page positions and Trino logical bytes");
    }
    const std::unordered_map<std::int32_t, xduckdb::protocol::Scalar> partition_values{
        {17, xduckdb::protocol::Scalar{std::int64_t{7}}}};
    {
        xduckdb::iceberg::ParquetScan partition_metrics_scan(
            connection, whole, {{17, ColumnType::bigint}}, std::nullopt, partition_values);
        const auto partition_metrics = partition_metrics_scan.input_metrics();
        require(partition_metrics.compressed_bytes == 0 && partition_metrics.selected_rows == 10000,
                "Identity partition columns must not add Parquet column chunk bytes");
        while (partition_metrics_scan.next()) {
        }
    }
    auto first = xduckdb::iceberg::scan_bigint(connection, {path.string(), 0, split, length}, 17);
    auto rest = xduckdb::iceberg::scan_bigint(connection, {path.string(), split, length - split, length}, 17);
    require(!first.empty() && !rest.empty(), "Both adjacent splits must return rows");
    {
        using namespace xduckdb::iceberg;
        const ParquetQuery filter{"SELECT *", " WHERE c0 IN (0, 1, 9999)"};
        const Split left{path.string(), 0, split, length};
        const Split right{path.string(), split, length - split, length};
        const Split empty{path.string(), 0, 0, length};
        const auto check = [&](const Split& a, const Split& b, BigintRows expected, std::uint64_t physical) {
            ParquetScan scan(connection, a, {{17, ColumnType::bigint}}, {}, {}, {}, &filter, &b);
            BigintRows values;
            while (const auto rows = scan.next_columns(4096)) {
                const auto& batch = std::get<xduckdb::protocol::BigintColumn>(rows->columns.front());
                values.insert(values.end(), batch.begin(), batch.end());
            }
            std::sort(values.begin(), values.end());
            const auto metrics = scan.input_metrics();
            require(values == expected && metrics.selected_rows == physical && metrics.processed_rows == values.size(),
                    "A paired scan must preserve row groups, multiplicity and input accounting");
            if (physical == 10000) require(metrics.compressed_bytes == whole_metrics.compressed_bytes,
                                            "Paired scan compressed bytes differ from whole file");
        };
        check(left, right, {0, 9999}, 10000);
        check(whole, whole, {0, 0, 9999, 9999}, 20000);
        check(empty, whole, {0, 9999}, 10000);
        check(whole, empty, {0, 9999}, 10000);
        check(empty, empty, {}, 0);
        const std::filesystem::path peer_path = "iceberg-split-peer.parquet";
        query(connection, "COPY (SELECT 42::BIGINT AS old_id) TO 'iceberg-split-peer.parquet' "
                          "(FORMAT parquet, FIELD_IDS {old_id: 17})");
        const auto size = std::filesystem::file_size(peer_path);
        const Split peer{peer_path.string(), 0, size, size};
        {
            ParquetScan scan(connection, whole, {{17, ColumnType::bigint}}, {}, {}, {}, nullptr, &peer);
            BigintRows values;
            while (const auto rows = scan.next_columns(4096)) {
                const auto& batch = std::get<xduckdb::protocol::BigintColumn>(rows->columns.front());
                values.insert(values.end(), batch.begin(), batch.end());
            }
            require(values.size() == 10001 && std::count(values.begin(), values.end(), 42) == 2 &&
                    std::count(values.begin(), values.end(), std::nullopt) == 1,
                    "Unfiltered probe inputs must bind field IDs separately in each file");
        }
        std::filesystem::remove(peer_path);
    }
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
    xduckdb::iceberg::ParquetInputMetrics first_metrics;
    {
        xduckdb::iceberg::ParquetScan first_metrics_scan(
            connection, {path.string(), 0, split, length}, {{17, ColumnType::bigint}});
        first_metrics = first_metrics_scan.input_metrics();
        while (first_metrics_scan.next()) {
        }
    }
    require(first_metrics.compressed_bytes > 0 && first_metrics.selected_rows > 0 &&
            first_metrics.selected_rows < 10000,
            "Byte-range split must report only its selected row groups");
    xduckdb::iceberg::ParquetInputMetrics rest_metrics;
    {
        xduckdb::iceberg::ParquetScan rest_metrics_scan(
            connection, {path.string(), split, length - split, length}, {{17, ColumnType::bigint}});
        rest_metrics = rest_metrics_scan.input_metrics();
        while (rest_metrics_scan.next()) {
        }
    }
    require(rest_metrics.compressed_bytes > 0 &&
            first_metrics.selected_rows + rest_metrics.selected_rows == 10000,
            "Adjacent split metrics must partition all physical rows");

    const std::filesystem::path varchar_metrics_path = "iceberg-varchar-metrics.parquet";
    query(connection,
        "COPY (SELECT i AS renamed_id, CASE WHEN i = 1 THEN NULL WHEN i = 2 THEN '' ELSE repeat('x', i) END AS label "
        "FROM range(4) t(i)) TO 'iceberg-varchar-metrics.parquet' "
        "(FORMAT parquet, FIELD_IDS {renamed_id: 17, label: 18})");
    const auto varchar_size = std::filesystem::file_size(varchar_metrics_path);
    xduckdb::iceberg::ParquetScan varchar_metrics_scan(
        connection, {varchar_metrics_path.string(), 0, varchar_size, varchar_size},
        {{18, ColumnType::varchar}, {17, ColumnType::bigint}});
    // 96 字节头部加一行，最后一行含 3 字节字符串，恰好达到预算。
    const xduckdb::protocol::VarcharColumn labels{"", std::nullopt, "", "xxx"};
    for (std::size_t row = 0; row < labels.size(); ++row) {
        const auto page = varchar_metrics_scan.next_columns(117);
        require(page && page->count == 1 &&
                std::get<xduckdb::protocol::VarcharColumn>(page->columns.at(0)).at(0) == labels[row] &&
                std::get<xduckdb::protocol::BigintColumn>(page->columns.at(1)).at(0) == static_cast<std::int64_t>(row),
                "A bounded projection must keep nulls and channel positions across chunks");
    }
    require(!varchar_metrics_scan.next_columns(117), "Bounded projection must stop after the final row");
    const auto varchar_metrics = varchar_metrics_scan.input_metrics();
    require(varchar_metrics.processed_rows == 4,
            "Processed VARCHAR rows must count every returned position");
    require(varchar_metrics.processed_bytes == 4 * (5 + 9) + 3,
            "Processed VARCHAR bytes must include offsets and non-null payload lengths");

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
    {
        xduckdb::iceberg::ParquetScan deleted_metrics_scan(
            connection, {path.string(), 0, split, length, {{delete_path.string(), std::filesystem::file_size(delete_path), 5}},
                          10000, "local:///a.parquet"},
            {{17, ColumnType::bigint}});
        while (deleted_metrics_scan.next()) {
        }
        const auto deleted_metrics = deleted_metrics_scan.input_metrics();
        require(deleted_metrics.selected_rows == 2048 &&
                deleted_metrics.processed_rows == 2047 && deleted_metrics.processed_bytes == 2047 * 9,
                "Processed input must exclude position deletes while physical positions remain pre-delete");
    }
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
    std::filesystem::remove(varchar_metrics_path);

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
                "tableType":"DATA","formatVersion":2,"limit":null,
                "nameMappingJson":"{\"fields\":[{\"names\":[\"id\"],\"field-id\":17}]}",
                "enforcedPredicate":{"columnDomains":[]},"unenforcedPredicate":{"columnDomains":[]},
                "storageProperties":{
                    "schema.name-mapping.default":"[{\"names\":[\"id\"],\"field-id\":17}]",
                    "write.format.default":"PARQUET","write.parquet.compression-codec":""
                }
            }},
            "assignments":{"6|bigint|id":{"type":"bigint","baseType":"bigint","path":[],
                "baseColumnIdentity":{"id":17,"typeCategory":"PRIMITIVE"}}}
        }
    })";
    const auto schema_plan = [&](std::string_view field_properties) {
        auto with_schema = fragment;
        const std::string marker = "\"storageProperties\":{";
        const std::string schema = R"("tableSchemaJson":"{\"type\":\"struct\",\"fields\":[{\"id\":17,\"type\":\"long\",)" +
            std::string(field_properties) + R"(}]}","storageProperties":{)";
        with_schema.replace(with_schema.find(marker), marker.size(), schema);
        return xduckdb::plan::decode_bigint_scan_plan(with_schema, "lake:normal:example");
    };
    auto reject_storage_properties = [&](const std::string& properties) {
        auto request = fragment;
        const std::string marker = "\"storageProperties\":{";
        const auto begin = request.find(marker);
        const auto value_begin = begin + marker.size();
        auto depth = 1;
        auto value_end = value_begin;
        while (depth > 0) {
            if (request[value_end] == '{') {
                ++depth;
            } else if (request[value_end] == '}') {
                --depth;
            }
            ++value_end;
        }
        request.replace(begin, value_end - begin, "\"storageProperties\":" + properties);
        try {
            xduckdb::plan::decode_bigint_scan_plan(request, "lake:normal:example");
        } catch (const std::invalid_argument&) {
            return;
        }
        throw std::runtime_error("Unsupported Iceberg storage properties were accepted");
    };
    reject_storage_properties(R"({"write.format.default":"ORC"})");
    reject_storage_properties(R"({"unknown.property":"value"})");
    reject_storage_properties(R"({"write.format.default":42})");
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

void independent_remote_retry(duckdb_connection connection)
{
    using xduckdb::protocol::RemoteSplit;
    using xduckdb::task::RemoteFetch;
    using xduckdb::task::RemotePage;
    using xduckdb::task::ScanState;
    const auto update = R"({
        "extraCredentials":{},"tableCredentials":{},"dynamicFilterDomains":{},"speculative":false,
        "outputIds":{"@type":"pipelined","version":1,"type":"PARTITIONED","noMoreBufferIds":true,"buffers":{"0":0}},
        "fragment":{
            "partitionedSources":[],"languageFunctions":{},
            "outputPartitioningScheme":{
                "partitioning":{"handle":{"scaleWriters":false,
                    "connectorHandle":{"partitioning":"SINGLE","function":"SINGLE"}},"arguments":[]},
                "outputLayout":[{"name":"id","type":"bigint"}],"replicateNullsAndAny":false
            },
            "root":{"@type":"remoteSource","id":"input","sourceFragmentIds":["1"],
                "outputs":[{"name":"id","type":"bigint"}],"retryPolicy":"NONE","exchangeType":"GATHER"}
        },
        "splitAssignments":[{"planNodeId":"input","noMoreSplits":true,"splits":[
            {"sequenceId":1,"planNodeId":"input","split":{"catalogHandle":"$remote:normal:remote","connectorSplit":{
                "@type":"system:io.trino.split.RemoteSplit","exchangeInput":{"@type":"direct",
                "taskId":"fixture.1.0.0","location":"http://127.0.0.1:8080/v1/task/fixture.1.0.0/results/0"}}}},
            {"sequenceId":2,"planNodeId":"input","split":{"catalogHandle":"$remote:normal:remote","connectorSplit":{
                "@type":"system:io.trino.split.RemoteSplit","exchangeInput":{"@type":"direct",
                "taskId":"fixture.1.1.0","location":"http://127.0.0.1:8080/v1/task/fixture.1.1.0/results/0"}}}}
        ]}]
    })";
    std::vector<std::string> calls;
    const auto fetch = [&](const RemoteSplit& split, std::uint64_t token, std::string_view instance) -> RemoteFetch {
        calls.push_back(split.producer);
        if (split.producer == "fixture.1.0.0") {
            require(token == 0, "An empty producer reply must preserve its token");
            return {RemotePage{"17", 0, !instance.empty(), {}}, {}};
        }
        if (token == 0) {
            return {RemotePage{"18", 1, false, xduckdb::protocol::encode_bigint_pages({{42}})}, {}};
        }
        require(token == 1 && instance == "18", "A successful peer must continue at its next token");
        return {RemotePage{"18", 1, true, {}}, {}};
    };
    xduckdb::task::ScanTask consumer(connection, "lake:normal:example", ".", update, 2048, "fixture.0.0.0", fetch);
    std::mutex mutex;
    std::unique_lock<std::mutex> lock(mutex);
    require(consumer.step() == ScanState::ready_for_remote, "The first producer must be eligible");
    consumer.fetch_remote_page(lock);
    require(consumer.step() == ScanState::running,
            "An empty reply delayed an unrelated ready producer");
    require(consumer.step() == ScanState::ready_for_remote, "The second producer must be eligible immediately");
    require(consumer.remote_retry_delay() == std::chrono::milliseconds::zero(),
            "The ready producer must not inherit the empty producer's retry delay");
    consumer.fetch_remote_page(lock);
    require(consumer.step() == ScanState::running && consumer.step() == ScanState::running,
            "The ready producer's page must be consumed and flushed to the output buffer");
    const auto output = consumer.results(0, 2048);
    require(calls == std::vector<std::string>{"fixture.1.0.0", "fixture.1.1.0"} &&
                output.pages.size() == 1 &&
                xduckdb::protocol::decode_bigint_page(output.pages.front()) == xduckdb::protocol::BigintColumn{42},
            "The ready producer did not deliver exactly one row");
    consumer.cancel();
    require(consumer.state() == ScanState::canceled && consumer.retained_page_bytes() == 0,
            "Cancel must release the deferred producer and retained pages");

    const auto poll = [](const RemoteSplit& split, std::uint64_t, std::string_view) -> RemoteFetch {
        if (split.producer == "fixture.1.0.0") std::this_thread::sleep_for(std::chrono::milliseconds(35));
        return {RemotePage{"17", 0, false, {}}, {}};
    };
    xduckdb::task::ScanTask delayed(connection, "lake:normal:example", ".", update, 2048, "fixture.0.0.0", poll);
    for (int i = 0; i < 2; ++i) {
        require(delayed.step() == ScanState::ready_for_remote, "Expected a producer to poll");
        delayed.fetch_remote_page(lock);
        require(delayed.step() == ScanState::running, "Empty long poll must keep the task running");
    }
    require(delayed.remote_retry_delay() == std::chrono::milliseconds::zero(),
            "A completed long poll must count towards the retry interval");
    delayed.cancel();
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
            const xduckdb::protocol::Int32Column dates{-1, std::nullopt, 0, 10957};
            const xduckdb::protocol::BigintColumn short_decimal{-1234, std::nullopt, 0, 999999999999L};
            const xduckdb::protocol::Int128Column long_decimal{
                xduckdb::protocol::Int128{-1, static_cast<std::uint64_t>(-123456789L)}, std::nullopt,
                xduckdb::protocol::Int128{0, 0}, xduckdb::protocol::Int128{5, 123456789L}};
            const auto typed = xduckdb::protocol::encode_projection({dates, short_decimal, long_decimal}, dates.size());
            require(typed == read_file(std::string(argv[1]) + ".typed"), "Different Trino typed page bytes");
            std::ofstream(std::string(argv[2]) + ".typed", std::ios::binary) << typed;
            xduckdb::protocol::BooleanColumn flags(65, false);
            flags[0] = true;
            flags[1] = std::nullopt;
            flags[2] = true;
            flags[64] = true;
            const auto boolean_page = xduckdb::protocol::encode_projection({flags}, flags.size());
            require(boolean_page == read_file(std::string(argv[1]) + ".boolean"), "Different Trino BOOLEAN page bytes");
            const auto decoded = xduckdb::protocol::decode_projection(boolean_page);
            require(std::get<xduckdb::protocol::BooleanColumn>(decoded.at(0)) == flags, "Failed to decode BIT_ARRAY");
            std::ofstream(std::string(argv[2]) + ".boolean", std::ios::binary) << boolean_page;
            const auto java_states = read_file(std::string(argv[1]) + ".decimal-states");
            using xduckdb::task::DecimalSum;
            std::vector<std::optional<std::string>> decimal_states;
            for (const std::int64_t amount : {17, -25, 70}) {
                DecimalSum partial;
                partial.add({amount < 0 ? -1 : 0, static_cast<std::uint64_t>(amount)});
                decimal_states.push_back(partial.serialize(false));
            }
            decimal_states.push_back(std::nullopt);
            // ±9 × 10^37，各累加两次，分别产生正负进位。
            for (const xduckdb::protocol::Int128 amount : {
                     xduckdb::protocol::Int128{4878909776184769953LL, 618659596260605952ULL},
                     xduckdb::protocol::Int128{-4878909776184769954LL, 17828084477448945664ULL}}) {
                DecimalSum partial;
                partial.add(amount);
                partial.add(amount);
                auto state = partial.serialize(false);
                require(state && state->size() == 24, "Native DECIMAL SUM did not serialize the carry");
                decimal_states.push_back(std::move(state));
            }
            xduckdb::protocol::VarcharColumn state_column;
            for (const auto& state : decimal_states) {
                state_column.push_back(state ? std::optional<std::string_view>(*state) : std::nullopt);
            }
            const auto native_states = xduckdb::protocol::encode_projection({state_column}, state_column.size());
            require(native_states == java_states, "Native DECIMAL SUM partial state differs from Trino");
            DecimalSum decimal_sum;
            decimal_sum.merge(java_states);
            const auto decimal_final = decimal_sum.finish(false);
            require(decimal_final == read_file(std::string(argv[1]) + ".decimal-final"),
                    "Native DECIMAL SUM did not combine Java states");
            std::ofstream(std::string(argv[2]) + ".decimal-final", std::ios::binary) << decimal_final;
            DecimalSum avg_first;
            DecimalSum avg_second;
            avg_first.add({0, 4});
            avg_second.add({-1, static_cast<std::uint64_t>(-11)});
            avg_second.add({-1, static_cast<std::uint64_t>(-6)});
            const auto first_avg_state = avg_first.serialize(true);
            const auto second_avg_state = avg_second.serialize(true);
            const auto avg_states = xduckdb::protocol::encode_projection(
                {xduckdb::protocol::VarcharColumn{*first_avg_state, *second_avg_state, std::nullopt}}, 3);
            const auto avg_state_path = std::string(argv[1]) + ".average-states";
            require(avg_states == read_file(avg_state_path), "Native AVG partial state differs from Trino");
            std::ofstream(std::string(argv[2]) + ".average-states", std::ios::binary) << avg_states;
            DecimalSum avg_merged;
            const auto java_avg_wire = read_file(avg_state_path);
            const auto java_avg_columns = xduckdb::protocol::decode_projection(java_avg_wire);
            for (const auto& value : std::get<xduckdb::protocol::VarcharColumn>(java_avg_columns.front())) {
                if (value) avg_merged.merge(*value, true);
            }
            const auto result = xduckdb::engine::narrow_numeric(*avg_merged.value(true, 12));
            const auto avg_final = xduckdb::protocol::encode_bigint_page({result});
            require(avg_final == read_file(std::string(argv[1]) + ".average-final"), "Native AVG final state differs from Trino");
            std::ofstream(std::string(argv[2]) + ".average-final", std::ios::binary) << avg_final;
            const xduckdb::protocol::BigintColumn keys{0, std::nullopt, -1, INT64_MIN, INT64_MAX, 1, -5, 5, 8, 123456789012345};
            std::ofstream partitions(std::string(argv[2]) + ".partitions");
            std::ofstream composite_partitions(std::string(argv[2]) + ".composite-partitions");
            const std::vector<xduckdb::protocol::ProjectionColumn> mixed_keys{text, dates, short_decimal, long_decimal};
            const std::vector<std::size_t> hash_channels{0, 1, 2, 3};
            for (const std::uint32_t buckets : {2, 3, 8, 127}) {
                std::vector<std::uint32_t> mapping;
                for (std::uint32_t bucket = 0; bucket < buckets; ++bucket) {
                    mapping.push_back((buckets - bucket) * 7);
                }
                for (const auto key : keys) {
                    partitions << xduckdb::exchange::bigint_partition(key, mapping) << '\n';
                }
                for (std::size_t row = 0; row < text.size(); ++row) {
                    composite_partitions << xduckdb::exchange::hash_partition(mixed_keys, row, hash_channels, mapping) << '\n';
                }
            }
            partitions.close();
            require(static_cast<bool>(partitions), "Could not write the native hash partitions");
            composite_partitions.close();
            require(static_cast<bool>(composite_partitions), "Could not write the native composite hash partitions");
            return 0;
        }
        require(argc == 1 || (argc == 2 && std::string_view(argv[1]) == "--make-fixture"),
                "Usage: iceberg_split_test [--make-fixture | <java-page> <native-page>]");
        split_boundaries();
        protocol();
        direct_exchange_location();
        result_buffer();
        terminal_task_results();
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
            query(connection,
                "COPY (SELECT i AS renamed_id FROM range(3) t(i)) "
                "TO 'broadcast-http-fixture.parquet' (FORMAT parquet, FIELD_IDS {renamed_id: 17})");
            duckdb_disconnect(&connection);
            duckdb_close(&database);
            return 0;
        }
        parquet(connection);
        partitioned_join(database);
        external_join();
        scalar_expressions_and_grouped_bigint_sum();
        decimal_extrema();
        bigint_extrema_arguments();
        scalar_like_and_decimal_division();
        varchar_projection(connection);
        typed_projection(connection);
        decimal_sum_states();
        ordered_projection(database);
        external_grouped_aggregation(database);
        nullable_field_evolution(connection);
        scan_aggregation_pipeline(connection);
        final_aggregation_pipeline(connection);
        broadcast_scan_filter(connection);
        streaming_join(connection);
        join_planning_settings(connection);
        streaming_join_aggregation(connection);
        streaming_join_distinct(connection);
        streaming_right_join_local_aggregation(connection);
        streaming_left_unique_single_bool_or(connection);
        streaming_join_with_final_having(connection);
        independent_remote_retry(connection);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        duckdb_disconnect(&connection);
        duckdb_close(&database);
        return 1;
    }
    duckdb_disconnect(&connection);
    duckdb_close(&database);
}
