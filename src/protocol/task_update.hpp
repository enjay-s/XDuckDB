#pragma once

#include "iceberg/split.hpp"

#include <bitset>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace xduckdb::protocol {

inline constexpr std::string_view trino_release = "484";
// Trino pipelined output buffer 的数量上限，协议解析、bitset 和分区编码共用该合同。
inline constexpr std::uint32_t max_output_partitions = 32;
// Trino 484 SplitWeight 的标准 raw value；线协议使用内部整数，比例 1.0 对应 100。
inline constexpr std::int64_t standard_split_weight = 100;

// Iceberg split 的协议序号和文件范围，sequence 用于重复更新去重。
struct IcebergSplit {
    std::uint64_t sequence;
    std::int64_t weight = standard_split_weight;
    iceberg::Split file;
};

// Direct Exchange split；host/port 访问前还要经过 TrinoNode 的 peer 白名单校验。
struct RemoteSplit {
    std::uint64_t sequence;
    std::int64_t weight = standard_split_weight;
    std::string producer;
    std::uint16_t port;
    std::uint32_t buffer;
    std::string host = "127.0.0.1";
    bool tls = false;

    bool operator==(const RemoteSplit& other) const
    {
        return sequence == other.sequence && weight == other.weight && producer == other.producer && port == other.port &&
               buffer == other.buffer && host == other.host && tls == other.tls;
    }
};

using Split = std::variant<IcebergSplit, RemoteSplit>;

// 返回两种 split 变体共有的权重 raw value。
inline std::int64_t split_weight(const Split& split)
{
    return std::visit([](const auto& value) { return value.weight; }, split);
}

// 累加 Trino raw weight。TaskStatus 字段是非负 long；极端权重总和超界时饱和到
// long 上限，避免有符号溢出产生负数，也避免状态发布线程被统计异常打断。
inline std::int64_t accumulate_split_weight(std::int64_t total, std::int64_t weight)
{
    if (weight > 0 && total > std::numeric_limits<std::int64_t>::max() - weight) {
        return std::numeric_limits<std::int64_t>::max();
    }
    return total + weight;
}

// 一个 planNodeId 对应的 split 批次；no_more_splits 封住该节点的后续输入。
struct SplitAssignment {
    std::string plan_node;
    std::vector<Split> splits;
    bool no_more_splits;
};

// 解码后的 TaskUpdate 是协议层自有对象；fragment 复制为独立字符串，split 中的
// host、路径和凭据字段也在此时完成复制，因此 HTTP body 释放后仍可用于 Task 构造。
struct TaskUpdate {
    std::optional<std::string> fragment;
    std::vector<SplitAssignment> assignments;
};

struct OutputBuffers {
    // Trino pipelined output buffer 的分配方式；类型决定消费者编号和 token 水位语义。
    enum class Type { partitioned, arbitrary, broadcast };
    Type type;
    std::uint64_t version;
    bool finalized;
    std::bitset<max_output_partitions> consumers;
};

// 返回拥有自身存储的 Fragment 和 split 分配。此处只解码请求，Task 创建时才绑定 Fragment。
// static_s3 表示使用部署提供的对象存储身份，Coordinator 下发的 FileIO 属性不参与访问授权。
// 非法 JSON、凭据形状、split 边界、RemoteSplit 形状或内存单位抛出 std::invalid_argument；
// 函数不发起网络连接，也不读取本地文件，因此不会因对象存储授权或 peer 白名单失败。
TaskUpdate decode_iceberg_task_update(std::string_view json, std::string_view catalog_id, bool static_s3 = false);

// 校验单份 pipelined 输出描述。Task 核对固定输出布局，广播缓冲检查登记版本和封口。
// json 必须是包含 outputIds 字段的 TaskUpdate JSON；函数不接受已经剥离 outputIds 外层的对象。
// 解析失败或消费者编号不满足 Trino 合同均抛出 std::invalid_argument。
OutputBuffers decode_output_buffers(std::string_view json);

// 从首包 Session 计算本节点的 Query Exchange 页额度。普通查询可降低 node_limit，
// resource_overcommit 使用 node_capacity。Task 注册侧为同一 Query 复用首次确定的额度。
// Session JSON 损坏或内存量非法时抛出 std::invalid_argument；无 Session 覆盖时原样返回 node_limit。
std::uint64_t decode_query_memory_limit(std::string_view json, std::uint64_t node_limit, std::uint64_t node_capacity);

}
