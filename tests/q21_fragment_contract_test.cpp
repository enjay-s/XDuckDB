#include "plan/fragment.hpp"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

#ifndef XDuckDB_TEST_FIXTURE_DIR
#error "XDuckDB_TEST_FIXTURE_DIR must point to tests/fixtures"
#endif

namespace {

void require(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::string read_fixture(const char* name)
{
    const std::string path = std::string(XDuckDB_TEST_FIXTURE_DIR) + "/" + name;
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "Could not open fixture: " + path);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

void check_fragment2()
{
    const auto fragment = read_fixture("q21_run156_fragment2.json");
    const auto plan = xduckdb::plan::decode_bigint_scan_plan(fragment, "lake:normal:default");

    require(plan.joins.size() == 1, "Run156 Fragment 2 must bind its q21 Join");
    require(plan.grouped_aggregation && plan.grouped_aggregation->partial &&
                plan.grouped_aggregation->keys.size() == 1,
            "Run156 Fragment 2 must bind the outer PARTIAL count");
    require(plan.finalize_local_aggregation && plan.finalize_local_aggregation->raw_input &&
                plan.finalize_local_aggregation->aggregates.size() == 1 &&
                plan.finalize_local_aggregation->aggregates.front().kind ==
                    xduckdb::plan::GroupedAggregationPlan::Aggregate::Kind::bool_or,
            "Run156 Fragment 2 must bind raw SINGLE bool_or");
    require(plan.upstream_aggregation && plan.upstream_aggregation->keys.size() == 9,
            "Run156 Fragment 2 must bind the left FINAL reducing aggregation");

    const auto& join = plan.joins.front();
    require(join.kind == xduckdb::plan::BigintJoinPlan::Kind::left &&
                join.left.node == "1748" && join.left.fragment == "3" &&
                join.right.node == "1334" && join.right.fragment == "8" &&
                join.left.width == 10 && join.right.width == 3 && join.right.broadcast,
            "Run156 Fragment 2 must retain the left UniqueId and REPLICATE right source identities");
    require(plan.join_input_projection.size() == 10,
            "The left UniqueId projection must preserve all ten Join probe channels");
}

void check_fragment3()
{
    const auto fragment = read_fixture("q21_run156_fragment3.json");
    const auto plan = xduckdb::plan::decode_bigint_scan_plan(fragment, "lake:normal:default");

    require(plan.joins.size() == 1, "Run156 Fragment 3 must bind its INNER Join");
    require(plan.grouped_aggregation && plan.grouped_aggregation->partial &&
                plan.grouped_aggregation->keys.size() == 9,
            "Run156 Fragment 3 must bind the INTERMEDIATE nine-key aggregation");
    require(plan.upstream_aggregation && plan.upstream_aggregation->keys.size() == 2 &&
                plan.upstream_aggregation->aggregates.empty(),
            "Run156 Fragment 3 must bind the PARTIAL table-scan aggregation");

    const auto& join = plan.joins.front();
    require(join.kind == xduckdb::plan::BigintJoinPlan::Kind::inner &&
                join.left.node == "8" && join.left.fragment.empty() &&
                join.right.node == "1332" && join.right.fragment == "4" &&
                join.left.width == 2 && join.right.width == 9 && join.right.broadcast,
            "Run156 Fragment 3 must retain the scan and REPLICATE remote source identities");
}

void check_run157_right_partitioned_fragment2()
{
    const auto fragment = read_fixture("q21_run157_right_partitioned_fragment2.json");
    const auto plan = xduckdb::plan::decode_bigint_scan_plan(fragment, "lake:normal:default");

    require(plan.joins.size() == 1, "Run157 Fragment 2 must bind its RIGHT Join");
    require(plan.grouped_aggregation && plan.grouped_aggregation->partial &&
                plan.grouped_aggregation->keys.size() == 1,
            "Run157 Fragment 2 must bind the outer PARTIAL count");
    require(plan.intermediate_aggregation && plan.intermediate_aggregation->partial &&
                plan.intermediate_aggregation->keys.size() == 10 &&
                plan.intermediate_aggregation->aggregates.size() == 1 &&
                plan.intermediate_aggregation->aggregates.front().kind ==
                    xduckdb::plan::GroupedAggregationPlan::Aggregate::Kind::bool_or,
            "Run157 Fragment 2 must bind the PARTIAL bool_or over the RIGHT Join");
    require(plan.finalize_local_aggregation && !plan.finalize_local_aggregation->raw_input &&
                plan.finalize_local_aggregation->keys.size() == 10 &&
                plan.finalize_local_aggregation->aggregates.size() == 1 &&
                plan.finalize_local_aggregation->aggregates.front().kind ==
                    xduckdb::plan::GroupedAggregationPlan::Aggregate::Kind::bool_or,
            "Run157 Fragment 2 must bind the FINAL bool_or of bool_or states");
    require(plan.upstream_aggregation && plan.upstream_aggregation->keys.size() == 9 &&
                plan.upstream_aggregation->aggregates.empty(),
            "Run157 Fragment 2 must bind the right nine-key reducing aggregation");

    const auto& join = plan.joins.front();
    require(join.kind == xduckdb::plan::BigintJoinPlan::Kind::right &&
                join.left.node == "1334" && join.left.fragment == "3" &&
                join.right.node == "1754" && join.right.fragment == "4" &&
                join.left.width == 3 && join.right.width == 10 && !join.right.broadcast,
            "Run157 Fragment 2 must retain the partitioned UniqueId source identities");
    require(plan.aggregate_join_right && plan.join_input_projection.size() == 10,
            "Run157 Fragment 2 must project the right UniqueId probe channels");
}

void check_bucket_mapping_required()
{
    auto fragment = read_fixture("q21_run156_fragment2.json");
    const std::string marker = ",\n    \"bucketToPartition\": [\n      0,\n      1\n    ]";
    const auto position = fragment.find(marker);
    require(position != std::string::npos, "Fragment 2 fixture must contain bucket mapping");
    fragment.erase(position, marker.size());
    try {
        xduckdb::plan::decode_bigint_scan_plan(fragment, "lake:normal:default");
        throw std::runtime_error("HASH output without bucket mapping was accepted");
    } catch (const std::invalid_argument&) {
    }
}

}  // namespace

int main()
{
    try {
        check_fragment2();
        check_fragment3();
        check_run157_right_partitioned_fragment2();
        check_bucket_mapping_required();
    } catch (const std::exception& error) {
        std::cerr << "q21 fragment contract FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "q21 fragment contract PASS\n";
    return 0;
}
