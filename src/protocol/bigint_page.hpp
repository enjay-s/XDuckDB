#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace xduckdb::protocol {

using BigintColumn = std::vector<std::optional<std::int64_t>>;
using BigintPage = std::vector<BigintColumn>;
using Int32Column = std::vector<std::optional<std::int32_t>>;
using ByteColumn = std::vector<std::optional<std::int8_t>>;
using BooleanColumn = std::vector<std::optional<bool>>;
// 128 位 DECIMAL 的补码表示，high 为有符号高位，low 为无符号低位。
struct Int128 {
    // 高 64 位保存有符号高位，低 64 位保存无符号低位；合并时按 128 位补码语义处理进位。
    std::int64_t high;
    std::uint64_t low;
};
using Int128Column = std::vector<std::optional<Int128>>;
// 编解码只借用变长值的二进制载荷。VARCHAR 和 VARBINARY 的物理编码相同。
using VarcharColumn = std::vector<std::optional<std::string_view>>;
using ProjectionColumn = std::variant<BigintColumn, VarcharColumn, Int32Column, Int128Column, ByteColumn, BooleanColumn>;
using ProjectionPage = std::vector<ProjectionColumn>;
enum class BlockType { long_array, variable_width, int_array, int128_array, bit_array };

// BlockType 只描述 Trino Page 的物理编码；DATE 与 INTEGER 可共享 INT_ARRAY，
// DECIMAL 的精度和刻度仍由计划层保留，不能从 BlockType 推导完整逻辑类型。

// 按 Trino Block 物理布局解码一次投影页。input_layout 必须与序列化列顺序一致。
struct PageProjection {
    std::vector<BlockType> input_layout;
    std::vector<std::size_t> output_channels;

    // 按 input_layout 解码 Page，并把 output_channels 映射为执行计划需要的列顺序。
    // 布局、列数或位置数不匹配时抛出协议异常，由 TaskUpdate/执行错误边界统一转换。
    ProjectionPage decode(std::string_view bytes) const;
};
using Scalar = std::variant<std::monostate, std::int64_t, std::string>;
inline constexpr std::size_t max_bigint_channels = 16;

// Trino 484 未压缩、未加密、单 LONG_ARRAY 列的序列化 Page；HTTP 响应封装单独处理。
std::string encode_bigint_page(const BigintColumn& values);
// 解码单 LONG_ARRAY Page，校验 Trino Page header、位置数和可选 checksum。
BigintColumn decode_bigint_page(std::string_view bytes);
// 按列数和每列位置数编码多列 BIGINT Page；调用方需保证各列等长且不超过通道上限。
std::string encode_bigint_columns(const BigintPage& columns);
// 将多类型列编码为一个 Trino Page；positions 是各列共同的行数。
std::string encode_projection(const std::vector<ProjectionColumn>& columns, std::size_t positions);
// 同一输入的并行解码共享单页位置上限，防止字典或 RLE 展开量随线程数翻倍。
inline constexpr std::size_t max_page_positions = 65536;
// 校验页头并返回行数，不解码列或持有输入视图。
std::size_t page_positions(std::string_view bytes);
// 字符串视图在输入序列化 Page 的内存释放前有效；调用方不得缓存到响应体之外。
ProjectionPage decode_projection(std::string_view bytes);
// 校验解码后的物理 Block 顺序与计划声明的布局完全一致。
void require_projection_layout(const ProjectionPage& columns, const std::vector<BlockType>& layout);
// 按 Block 类型构造指定行数的全空列。
ProjectionColumn empty_column(BlockType type);
// 构造与输入布局等宽的全空投影页。
ProjectionPage empty_projection(const ProjectionPage& columns);
// 将源页第 row 行追加到目标页；调用方需保证两页布局一致。
void append_projection_row(ProjectionPage& destination, const ProjectionPage& source, std::size_t row);
// 估算一行在 Trino 编码中的逻辑载荷大小，用于输出字节限额。
std::size_t projection_row_bytes(const ProjectionPage& columns, std::size_t row);
// 解码 JSON 中 base64 编码的固定宽度数值 Block，并按 positions 还原空值。
ProjectionColumn decode_numeric_block(std::string_view base64, std::size_t positions);
// 解码单值可变宽度 Block；缺失或空值由调用上下文按 Scalar 语义处理。
std::optional<std::string> decode_variable_block(std::string_view base64);
// 解码多位置可变宽度 Block，空字符串与 NULL 通过 optional 区分。
std::vector<std::optional<std::string>> decode_variable_block(std::string_view base64, std::size_t positions);
// 从数值列读取指定行；越界或类型不匹配由调用方按计划绑定错误处理。
std::optional<Int128> numeric_value(const ProjectionColumn& column, std::size_t row);
// 解码单页多列 BIGINT；输入必须恰好包含计划声明的列和公共位置数。
BigintPage decode_bigint_columns(std::string_view bytes);
// 解码一个包含多个独立 BIGINT Page 的响应体；checksum 合同可由受控测试显式关闭。
std::vector<BigintPage> decode_bigint_column_pages(std::string_view body, bool checksum = true);
// 返回的页视图与响应体共用内存，调用方应在释放响应体前消费。
std::vector<std::string_view> split_serialized_pages(std::string_view body, bool checksum = true);
// 单值 Block 与离散等值 Domain 的双位置 RLE 使用独立的 Trino JSON Block 编码。
Scalar decode_scalar_block(std::string_view base64, bool varchar, unsigned positions = 1);
// 校验 Block 解码后确为空单值 Block 且没有尾随字节；用于确认边界或 Domain 不携带值。
void require_empty_scalar_block(std::string_view base64, bool varchar);

// 484 结果响应体。默认启用与 Trino ABORT 模式一致的完整性校验。
std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum = true);
// 解码一个 HTTP 响应中的多页连续 Block；checksum=false 仅用于受控组件测试。
std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum = true);
// 为已序列化的独立 Page 增加 Trino 多页 framing。
std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum = true);

// 所有权合同：encode_* 返回独立字符串；decode_*_projection 的整数列拥有数据，
// 但 VARCHAR 列中的 string_view 仍指向输入 Page。split_serialized_pages 只返回
// 指向响应体的页视图，调用方必须保持 body 不变直到消费结束。协议形状、布局、
// 位置数、checksum 或 frame 非法时抛出 std::invalid_argument。

}
