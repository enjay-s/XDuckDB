#include "protocol/bigint_page.hpp"
#include "protocol/result_http.hpp"

#include "zstd/common/xxhash.hpp"
#include <openssl/evp.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <type_traits>

namespace xduckdb::protocol {
namespace {

constexpr std::string_view encoding_name = "LONG_ARRAY";
constexpr std::size_t max_positions = max_page_positions;
constexpr std::size_t max_response_bytes = 32 * 1024 * 1024;
constexpr std::uint32_t pages_magic = 0xfea4f001;
constexpr std::uint64_t no_checksum = 0x0123456789abcdef;

// 按 Trino 小端线格式写入固定宽度整数；宽度来自 Block 编码，调用方必须保证值可容纳。
// 不做符号扩展或溢出截断，超宽值属于调用方合同错误。
// output 是调用方拥有的 Page/Block body；width 必须与编码和列 C++ 类型一致。
void append(std::string& output, std::uint64_t value, unsigned width)
{
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    output.append(reinterpret_cast<const char*>(&value), width);
#else
    for (unsigned byte = 0; byte < width; ++byte) {
        output += static_cast<char>((value >> (byte * 8)) & 0xff);
    }
#endif
}

// 从当前读取位置精确取走 size 字节；返回视图仍借用输入缓冲区。
// 越界时抛出协议错误；调用方不得在输入缓冲区释放后保存返回视图。
std::string_view take(std::string_view& input, std::size_t size)
{
    if (size > input.size()) {
        throw std::invalid_argument("Truncated Trino Block or Page");
    }
    const auto result = input.substr(0, size);
    input.remove_prefix(size);
    return result;
}

// 读取一个无符号小端整数，并把读取位置推进到该字段之后。
// width 只能是 1、2、4 或 8；调用方负责把返回位模式转换为对应有符号类型。
// 输入视图只在解码调用期间有效；函数只返回数值，不保存对 bytes 的引用。
std::uint64_t read(std::string_view& input, unsigned width)
{
    const auto bytes = take(input, width);
    std::uint64_t result = 0;
    for (unsigned byte = 0; byte < width; ++byte) {
        result |= std::uint64_t(static_cast<unsigned char>(bytes[byte])) << (byte * 8);
    }
    return result;
}

// 对整组序列化 Page 计算 XXH64。禁用校验时返回固定占位值，避免合法摘要恰好等于占位值。
// 输入必须是一个或多个连续 Page 的完整字节；启用校验时由调用方比较线上 checksum。
std::uint64_t pages_checksum(std::string_view serialized_pages, bool enabled)
{
    if (!enabled) {
        return no_checksum;
    }
    const auto checksum = duckdb_zstd::XXH64(serialized_pages.data(), serialized_pages.size(), 0);
    return checksum == no_checksum ? checksum + 1 : checksum;
}

// 生成 Trino 空值位图。位图以 64 行一个 word 打包，并返回实际非空行数。
// 空 optional 表示 NULL；位图位为 1 表示非空。调用方必须保证所有列行数相同。
// values 中不存在的 optional 视为 NULL；valid_count 输出非 NULL 行数，供 Block 长度字段使用。
// 编码 Trino 空值位图。函数返回是否存在 NULL，并通过 valid_count 输出非空值数量；调用方必须保证各列行数一致。
template <typename Column>
bool append_validity(std::string& body, const Column& values, std::size_t& valid_count)
{
    // 全有效列省去位图分配和逐位写入。
    if (std::all_of(values.begin(), values.end(), [](const auto& value) { return value.has_value(); })) {
        valid_count = values.size();
        append(body, valid_count, 4);
        append(body, 0, 1);
        return false;
    }
    std::vector<std::uint64_t> validity((values.size() + 63) / 64);
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (values[i]) {
            validity[i / 64] |= std::uint64_t{1} << (i % 64);
            ++valid_count;
        }
    }
    append(body, values.size(), 4);
    const bool has_null = valid_count != values.size();
    append(body, has_null, 1);
    if (has_null) {
        for (const auto word : validity) {
            append(body, word, 8);
        }
    }
    return has_null;
}

// 编码固定宽度列的名称、空值位图和非空值；NULL 行不写入数据载荷，只由位图表达。
// 模板列必须使用与 Block 编码匹配的 C++ 类型；输出追加到调用方拥有的 string。
// Int128 按 Trino 要求先写高 64 位再写低 64 位；其他宽度由类型 sizeof 决定。
// 编码固定宽度 Block 的名称、位图和非空值。NULL 行只占用位图，Int128 按 Trino 的高 64 位在前布局写入。
template <typename Column>
void append_fixed_column(std::string& body, std::string_view name, const Column& values)
{
    append(body, name.size(), 4);
    body += name;
    std::size_t valid_count = 0;
    if (append_validity(body, values, valid_count)) {
        append(body, valid_count, 4);
    }
    for (const auto& value : values) {
        if (value) {
            if constexpr (std::is_same_v<Column, Int128Column>) {
                append(body, static_cast<std::uint64_t>(value->high), 8);
                append(body, value->low, 8);
            } else {
                append(body, static_cast<std::uint64_t>(*value), sizeof(*value));
            }
        }
    }
}

// 追加 LONG_ARRAY Block；该编码同时承载 BIGINT 和可安全放入 int64 的 DECIMAL/日期值。
// 追加 BIGINT/LONG_ARRAY Block；调用方提供的列在函数返回后仍可由调用方继续管理。
void append_column(std::string& body, const BigintColumn& values)
{
    append_fixed_column(body, encoding_name, values);
}

// 追加 INT_ARRAY Block；用于 32 位整数和共享该物理编码的逻辑类型。
// 追加 INT_ARRAY Block，供 INTEGER 及共享该物理编码的逻辑类型使用。
void append_column(std::string& body, const Int32Column& values)
{
    append_fixed_column(body, "INT_ARRAY", values);
}

// 追加 INT128_ARRAY Block；high 保存有符号高 64 位，low 保存无符号低 64 位。
// 追加 INT128_ARRAY Block，保留 DECIMAL 等类型所需的 128 位有符号语义。
void append_column(std::string& body, const Int128Column& values)
{
    append_fixed_column(body, "INT128_ARRAY", values);
}

// 追加 BYTE_ARRAY Block；当前用于单字节或固定宽度 8 位物理值。
// 追加 BYTE_ARRAY Block，用于单字节物理值。
void append_column(std::string& body, const ByteColumn& values)
{
    append_fixed_column(body, "BYTE_ARRAY", values);
}

// 追加 BIT_ARRAY Block，按 64 行一个 word 打包布尔值，NULL 位置由独立位图表达。
void append_column(std::string& body, const BooleanColumn& values)
{
    constexpr std::string_view name = "BIT_ARRAY";
    append(body, name.size(), 4);
    body += name;
    std::size_t valid_count = 0;
    append_validity(body, values, valid_count);
    for (std::size_t start = 0; start < values.size(); start += 64) {
        std::uint64_t word = 0;
        for (std::size_t row = start; row < values.size() && row - start < 64; ++row) {
            word |= std::uint64_t{values[row].value_or(false)} << (row - start);
        }
        append(body, word, 8);
    }
}

// VARCHAR 载荷按 offsets 中的连续区间写入，NULL 不占载荷但计入位图。
// 单行和整列载荷都受响应字节上限约束，超限在编码阶段失败而不是产生截断 Page。
// offsets 只记录非 NULL 值的累计长度；数据区按原始字符串顺序紧凑拼接。
// 追加 VARIABLE_WIDTH Block。offsets 记录非空字符串的累计边界，数据区紧凑拼接且不写入 NULL 载荷。
void append_column(std::string& body, const VarcharColumn& values)
{
    constexpr std::string_view name = "VARIABLE_WIDTH";
    append(body, name.size(), 4);
    body += name;
    std::size_t valid_count = 0;
    append_validity(body, values, valid_count);
    append(body, valid_count, 4);
    std::size_t offset = 0;
    for (const auto& value : values) {
        if (value) {
            if (value->size() > max_response_bytes - offset) {
                throw std::invalid_argument("Trino VARCHAR payload exceeds the byte limit");
            }
            offset += value->size();
            append(body, offset, 4);
        }
    }
    for (const auto& value : values) {
        if (value) {
            body.append(*value);
        }
    }
}

// 为已编码 Block body 写入 Trino Page 头。rawSize 与 serializedSize 在当前未压缩路径相同。
// body 按值接管以避免额外复制；positions 必须等于各 Block 的公共行数。
// 超过单页响应上限时抛出 invalid_argument，由 Task 错误路径收敛而不是发送截断页。
std::string wrap_page(std::string body, std::size_t positions)
{
    if (body.size() > max_response_bytes - 12) {
        throw std::invalid_argument("Trino page exceeds the byte limit");
    }
    std::string output;
    append(output, positions, 4);
    append(output, body.size(), 4);
    append(output, body.size(), 4);
    output += body;
    return output;
}

struct Validity {
    std::vector<std::uint64_t> words;
    bool nullable;

    // 返回某行是否存在非 NULL 值；word 数组按 64 行打包，越界 row 由调用方保证。
    bool valid(std::size_t row) const { return (words[row / 64] >> (row % 64)) & 1; }
};

// 读取 Block 空值位图。nullable=0 时所有行均非空；nullable=1 时必须读取 ceil(positions/64) 个 word。
// 返回的 words 保留未使用高位，valid() 只访问真实行号。
// bytes 会随读取推进；返回值拥有位图存储，不依赖原始 Page body。
Validity read_validity(std::string_view& bytes, std::size_t positions)
{
    const auto nullable = read(bytes, 1);
    if (nullable > 1) {
        throw std::invalid_argument("Invalid Trino Block validity flag");
    }
    std::vector<std::uint64_t> validity((positions + 63) / 64, UINT64_MAX);
    if (nullable) {
        for (auto& word : validity) {
            word = read(bytes, 8);
        }
    }
    return {std::move(validity), nullable != 0};
}

// 把小端解码得到的位模式按目标有符号整数宽度还原，避免算术右移依赖实现定义行为。
// 把小端读出的无符号位模式还原为目标有符号整数，避免依赖算术右移的实现定义行为。
template <typename Signed>
Signed signed_bits(std::uint64_t bits)
{
    using Unsigned = std::make_unsigned_t<Signed>;
    const auto value = static_cast<Unsigned>(bits);
    Signed result;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

// 解码固定宽度 Block。expected 是非空值数量；它必须与位图中的非空位一致，且数据字节不能越界。
// 对 INT128 按高 64 位有符号、低 64 位无符号的 Trino 布局还原。
// 结果列长度固定为 positions；NULL 位置保留为空 optional，非空值按行号写入。
// 解码固定宽度 Block。返回列的长度始终等于 positions，NULL 位置为空 optional；任何长度或位图不一致都抛协议错误。
template <typename Column>
Column read_fixed(std::string_view& bytes, std::size_t positions)
{
    using Value = typename Column::value_type::value_type;
    const auto validity = read_validity(bytes, positions);
    const auto expected = validity.nullable ? read(bytes, 4) : positions;
    constexpr unsigned byte_width = std::is_same_v<Value, Int128> ? 16 : sizeof(Value);
    if (expected > positions || expected * byte_width > bytes.size()) {
        throw std::invalid_argument("Invalid Trino fixed-width Block size");
    }
    Column result(positions);
    std::size_t actual = 0;
    for (std::size_t i = 0; i < positions; ++i) {
        if (validity.valid(i)) {
            if (actual == expected) {
                throw std::invalid_argument("Invalid Trino Block validity bitmap");
            }
            if constexpr (std::is_same_v<Value, Int128>) {
                const auto high = signed_bits<std::int64_t>(read(bytes, 8));
                result[i] = Int128{high, read(bytes, 8)};
            } else {
                result[i] = signed_bits<Value>(read(bytes, byte_width));
            }
            ++actual;
        }
    }
    if (actual != expected) {
        throw std::invalid_argument("Invalid Trino Block validity bitmap");
    }
    return result;
}

// 读取并校验 LONG_ARRAY Block 名称和行数，再交给固定宽度解码器。
// 名称或 Page positions 不匹配时拒绝，避免把其他 Block 编码误当作 BIGINT 列。
BigintColumn read_column(std::string_view& bytes, std::size_t positions)
{
    if (take(bytes, read(bytes, 4)) != encoding_name || read(bytes, 4) != positions) {
        throw std::invalid_argument("Unsupported Trino BIGINT page encoding");
    }
    return read_fixed<BigintColumn>(bytes, positions);
}

// 解码 VARIABLE_WIDTH Block。offsets 必须单调不减，payload 视图只借用 bytes。
// 每个非空行得到独立 string_view；调用方必须在原始 Page body 存活期内消费这些视图。
// 该函数本身不复制字符串；需要长期保存时，调用方必须把 string_view 转成 string。
VarcharColumn read_variable(std::string_view& bytes, std::size_t positions)
{
    const auto validity = read_validity(bytes, positions);
    const auto count = read(bytes, 4);
    if (count > positions || count * 4 > bytes.size()) {
        throw std::invalid_argument("Invalid Trino variable-width offset count");
    }
    std::vector<std::size_t> offsets;
    offsets.reserve(count + 1);
    offsets.push_back(0);
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = read(bytes, 4);
        if (offset < offsets.back()) {
            throw std::invalid_argument("Trino variable-width offsets are not ordered");
        }
        offsets.push_back(offset);
    }
    const auto payload = take(bytes, offsets.back());
    VarcharColumn values(positions);
    std::size_t index = 0;
    for (std::size_t row = 0; row < positions; ++row) {
        if (validity.valid(row)) {
            if (index == count) {
                throw std::invalid_argument("Invalid Trino variable-width validity bitmap");
            }
            values[row] = payload.substr(offsets[index], offsets[index + 1] - offsets[index]);
            ++index;
        }
    }
    if (index != count) {
        throw std::invalid_argument("Invalid Trino variable-width validity bitmap");
    }
    return values;
}

// 解码 BIT_ARRAY。每个 word 保存 64 个布尔位，NULL 仍由独立 validity 位图表达。
// 布尔数据字始终按行紧凑读取；无效高位和 NULL 行不写入 optional 值。
BooleanColumn read_boolean(std::string_view& bytes, std::size_t positions)
{
    const auto validity = read_validity(bytes, positions);
    BooleanColumn values(positions);
    for (std::size_t start = 0; start < positions; start += 64) {
        const auto word = read(bytes, 8);
        for (std::size_t row = start; row < positions && row - start < 64; ++row) {
            if (validity.valid(row)) {
                values[row] = (word >> (row - start)) & 1;
            }
        }
    }
    return values;
}

// 按 Block 名称分派解码器，并支持 RLE/DICTIONARY 包装。
// 包装层递归只允许一层；字典 ID 和 RLE 展开后的位置数都必须受 Page positions 约束。
// 普通 Block 直接解码；包装层先展开为与 Page positions 等长的列，再交给上层做布局校验。
ProjectionColumn read_projection_column(std::string_view& bytes, std::size_t positions, bool allow_wrapper = true)
{
    const auto name = take(bytes, read(bytes, 4));
    if (read(bytes, 4) != positions) {
        throw std::invalid_argument("Trino Block position count differs from its Page");
    }
    if (name == encoding_name) return read_fixed<BigintColumn>(bytes, positions);
    if (name == "INT_ARRAY") return read_fixed<Int32Column>(bytes, positions);
    if (name == "INT128_ARRAY") return read_fixed<Int128Column>(bytes, positions);
    if (name == "BYTE_ARRAY") return read_fixed<ByteColumn>(bytes, positions);
    if (name == "BIT_ARRAY") return read_boolean(bytes, positions);
    if (name == "VARIABLE_WIDTH") return read_variable(bytes, positions);
    if (allow_wrapper && name == "RLE") {
        auto value = read_projection_column(bytes, 1, false);
        std::visit([&](auto& column) {
            const auto item = column.front();
            column.assign(positions, item);
        }, value);
        return value;
    }
    if (allow_wrapper && name == "DICTIONARY") {
        // 字典本身是平坦 ValueBlock。先探查其长度，再交给同一解码器校验。
        auto header = bytes;
        take(header, read(header, 4));
        const auto size = read(header, 4);
        if (size > positions || size > max_positions) {
            throw std::invalid_argument("Trino dictionary exceeds its Block position count");
        }
        const auto dictionary = read_projection_column(bytes, size, false);
        return std::visit([&](const auto& values) -> ProjectionColumn {
            std::decay_t<decltype(values)> result;
            result.reserve(positions);
            for (std::size_t row = 0; row < positions; ++row) {
                const auto id = read(bytes, 4);
                if (id >= size) {
                    throw std::invalid_argument("Trino dictionary ID is out of bounds");
                }
                result.push_back(values[id]);
            }
            return result;
        }, dictionary);
    }
    throw std::invalid_argument("Unsupported Trino projection Block encoding");
}

struct PageHeader {
    std::size_t positions;
    std::size_t channels;
};

// 读取并校验 Trino Page 头。当前路径要求 raw size 等于 serialized size，且 header 声明长度正好覆盖剩余字节。
// channels 是 Block 数量；positions 和 channels 均受当前实现的组件上限约束。
PageHeader read_page_header(std::string_view& bytes)
{
    const auto positions = read(bytes, 4);
    const auto raw_size = read(bytes, 4);
    const auto stored_size = read(bytes, 4);
    if (positions > max_positions || raw_size != stored_size || stored_size != bytes.size()) {
        throw std::invalid_argument("Unsupported Trino Page header");
    }
    const auto channels = read(bytes, 4);
    if (channels == 0 || channels > max_bigint_channels) {
        throw std::invalid_argument("Unsupported Trino Page channel count");
    }
    return {positions, channels};
}

// 解码 JSON Block 中的标准 base64，并重新编码做规范化校验，拒绝非规范填充或等价改写。
// 输入长度有界，避免单个 TaskUpdate JSON 触发超大解码分配。
// 返回独立 decoded bytes；原始 base64 string_view 只在函数调用期间使用。
std::string decode_block_base64(std::string_view encoded)
{
    if (encoded.empty() || encoded.size() > 8192 || encoded.size() % 4 != 0) {
        throw std::invalid_argument("Invalid Trino scalar block size");
    }
    std::string decoded(encoded.size() / 4 * 3, '\0');
    const auto size = EVP_DecodeBlock(reinterpret_cast<unsigned char*>(decoded.data()),
                                      reinterpret_cast<const unsigned char*>(encoded.data()), encoded.size());
    const auto padding = encoded.substr(encoded.size() - 2) == "==" ? 2 : encoded.back() == '=' ? 1 : 0;
    if (size < padding) {
        throw std::invalid_argument("Invalid Trino scalar block base64");
    }
    decoded.resize(size - padding);
    std::string canonical(encoded.size() + 1, '\0');
    const auto written = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(canonical.data()),
                                        reinterpret_cast<const unsigned char*>(decoded.data()), decoded.size());
    if (std::string_view(canonical.data(), written) != encoded) {
        throw std::invalid_argument("Invalid Trino scalar block base64");
    }
    return decoded;
}

// 解码单值或两位置 RLE 标量 Block。positions=0 用于空 Domain，positions=2 用于等值边界。
// 对 VARCHAR 只返回第一个非空标量；调用方需先按 positions 校验 RLE 头部和字节耗尽。
Scalar read_scalar(std::string_view& bytes, bool varchar, unsigned positions)
{
    if (!varchar) {
        const auto values = read_column(bytes, positions);
        return !values.empty() && values.front() ? Scalar(*values.front()) : Scalar{};
    }
    if (take(bytes, read(bytes, 4)) != "VARIABLE_WIDTH" || read(bytes, 4) != positions) {
        throw std::invalid_argument("Unsupported Trino VARCHAR scalar block");
    }
    const auto nullable = read(bytes, 1);
    if (nullable > 1 || (positions == 0 && nullable != 0)) {
        throw std::invalid_argument("Invalid Trino VARCHAR scalar null flag");
    }
    const auto valid = nullable ? read(bytes, 8) : positions;
    if (valid > positions || read(bytes, 4) != valid) {
        throw std::invalid_argument("Invalid Trino VARCHAR scalar offset count");
    }
    if (valid == 0) {
        return {};
    }
    return std::string(take(bytes, read(bytes, 4)));
}

}

// 解码计划 Domain 或常量中的标量 Block。positions=1 表示单值，positions=2 表示 RLE 等值边界。
// 返回的 Scalar 拥有字符串值；输入 base64 解码后的内存不暴露给调用方。
Scalar decode_scalar_block(std::string_view base64, bool varchar, unsigned positions)
{
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    if (positions != 1 && (positions != 2 || take(bytes, read(bytes, 4)) != "RLE" || read(bytes, 4) != positions)) {
        throw std::invalid_argument("Expected Trino equal-bound RLE block");
    }
    auto result = read_scalar(bytes, varchar, 1);
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino scalar block");
    }
    return result;
}

// 读取必须为空的标量 Block，用于拒绝当前版本不接受的非空 Domain 或边界。
void require_empty_scalar_block(std::string_view base64, bool varchar)
{
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    read_scalar(bytes, varchar, 0);
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after empty Trino block");
    }
}

// 编码多列 BIGINT Page。所有列必须等长且不超过单页 positions 上限。
// 返回完整 Page 字节；调用方负责把该 Page 放入 HTTP 响应或多 Page framing。
std::string encode_bigint_columns(const BigintPage& columns)
{
    if (columns.empty() || columns.size() > max_bigint_channels || columns.front().size() > max_positions) {
        throw std::invalid_argument("Trino BIGINT page exceeds the component size limit");
    }
    const auto positions = columns.front().size();
    std::string body;
    append(body, columns.size(), 4);
    for (const auto& column : columns) {
        if (column.size() != positions) {
            throw std::invalid_argument("Trino BIGINT columns have different position counts");
        }
        append_column(body, column);
    }
    return wrap_page(std::move(body), positions);
}

// 按已绑定投影布局编码多类型 Page。positions 是所有列的公共行数。
// 列类型不在此再次推断，调用方必须保证 ProjectionColumn 与 Fragment 布局一致。
std::string encode_projection(const std::vector<ProjectionColumn>& columns, std::size_t positions)
{
    if (columns.empty() || columns.size() > max_bigint_channels || positions > max_positions) {
        throw std::invalid_argument("Trino projection page exceeds the component size limit");
    }
    std::string body;
    append(body, columns.size(), 4);
    for (const auto& column : columns) {
        std::visit([&](const auto& values) {
            if (values.size() != positions) {
                throw std::invalid_argument("Trino projection columns have different position counts");
            }
            append_column(body, values);
        }, column);
    }
    return wrap_page(std::move(body), positions);
}

// 解码完整 BIGINT Page 并要求 Page 头后的字节恰好耗尽。
// 返回列拥有值；函数内解码出的 VARCHAR 视图在此重载中不会产生长期借用。
BigintPage decode_bigint_columns(std::string_view bytes)
{
    const auto [positions, channels] = read_page_header(bytes);
    BigintPage columns;
    columns.reserve(channels);
    for (std::size_t channel = 0; channel < channels; ++channel) {
        columns.push_back(read_column(bytes, positions));
    }
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino BIGINT columns");
    }
    return columns;
}

// 取页和完整解码共用页头校验，拒绝越界的行数和列数。
std::size_t page_positions(std::string_view bytes)
{
    return read_page_header(bytes).positions;
}

// 解码完整投影 Page，支持 BIGINT、INT、INT128、BYTE、BOOLEAN 和 VARCHAR Block。
// 返回的 VARCHAR optional 只借用 bytes；需要跨解码生命周期使用时必须先复制。
std::vector<ProjectionColumn> decode_projection(std::string_view bytes)
{
    const auto [positions, channels] = read_page_header(bytes);
    std::vector<ProjectionColumn> result;
    result.reserve(channels);
    for (std::size_t channel = 0; channel < channels; ++channel) {
        result.push_back(read_projection_column(bytes, positions));
    }
    if (!bytes.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino projection Blocks");
    }
    return result;
}

// 校验解码出的物理 Block 变体与 Fragment 声明的 BlockType 顺序完全一致。
// 列数不足或类型错位都会拒绝，避免后续输出按错误物理编码解释。
void require_projection_layout(const ProjectionPage& columns, const std::vector<BlockType>& layout)
{
    if (columns.size() != layout.size()) {
        throw std::invalid_argument("Trino Page width differs from the fragment");
    }
    for (std::size_t channel = 0; channel < columns.size(); ++channel) {
        const auto& column = columns[channel];
        bool matches = false;
        switch (layout[channel]) {
            case BlockType::long_array: matches = std::holds_alternative<BigintColumn>(column); break;
            case BlockType::variable_width: matches = std::holds_alternative<VarcharColumn>(column); break;
            case BlockType::int_array: matches = std::holds_alternative<Int32Column>(column); break;
            case BlockType::int128_array: matches = std::holds_alternative<Int128Column>(column); break;
            case BlockType::bit_array: matches = std::holds_alternative<BooleanColumn>(column); break;
        }
        if (!matches) {
            throw std::invalid_argument("Trino Block encoding differs from the fragment");
        }
    }
}

// 按 output_channels 重排投影列。同一源列被多个输出引用时复制，最后一次引用可移动。
// 返回的 ProjectionPage 已完成布局匹配；重复通道的生命周期由该函数内的复制/移动规则保证。
ProjectionPage PageProjection::decode(std::string_view bytes) const
{
    auto columns = decode_projection(bytes);
    require_projection_layout(columns, input_layout);
    ProjectionPage projected;
    projected.reserve(output_channels.size());
    for (auto channel = output_channels.begin(); channel != output_channels.end(); ++channel) {
        // 同一源列可以绑定到多个输出。最后一次引用接管已解码的列。
        auto& column = columns.at(*channel);
        if (std::find(channel + 1, output_channels.end(), *channel) == output_channels.end()) {
            projected.push_back(std::move(column));
        } else {
            projected.push_back(column);
        }
    }
    return projected;
}

// 构造指定物理类型的空列；用于空结果或需要保持通道形状的投影路径。
ProjectionColumn empty_column(BlockType type)
{
    switch (type) {
        case BlockType::long_array: return BigintColumn{};
        case BlockType::variable_width: return VarcharColumn{};
        case BlockType::int_array: return Int32Column{};
        case BlockType::int128_array: return Int128Column{};
        case BlockType::bit_array: return BooleanColumn{};
    }
    throw std::invalid_argument("Unsupported projection column type");
}

// 按输入列的物理变体创建同类型空列，不改变通道顺序和 Block 编码。
ProjectionPage empty_projection(const ProjectionPage& columns)
{
    ProjectionPage result;
    result.reserve(columns.size());
    for (const auto& column : columns) {
        result.emplace_back(std::visit([](const auto& values) -> ProjectionColumn {
            return std::decay_t<decltype(values)>{};
        }, column));
    }
    return result;
}

// 把 source 的指定行追加到 destination 的对应通道。调用方必须保证两页通道数一致且 row 有效。
void append_projection_row(ProjectionPage& destination, const ProjectionPage& source, std::size_t row)
{
    for (std::size_t channel = 0; channel < source.size(); ++channel) {
        std::visit([&](const auto& values) {
            std::get<std::decay_t<decltype(values)>>(destination[channel]).push_back(values[row]);
        }, source[channel]);
    }
}

// 估算一行投影在输出 Block 中的近似字节成本，用于响应大小或缓冲预算判断。
// VARCHAR 按实际字符串长度加偏移开销计算，固定宽度列按编码宽度计算。
std::size_t projection_row_bytes(const ProjectionPage& columns, std::size_t row)
{
    std::size_t bytes = 0;
    for (const auto& column : columns) {
        bytes += std::visit([row](const auto& values) -> std::size_t {
            using Value = typename std::decay_t<decltype(values)>::value_type::value_type;
            if constexpr (std::is_same_v<Value, std::string_view>) {
                return 5 + (values[row] ? values[row]->size() : 0);
            } else {
                return 1 + sizeof(Value);
            }
        }, column);
    }
    return bytes;
}

// 解码用于数值 Domain 的 base64 Block，并拒绝 VARCHAR 或尾随字节。
// positions 用于校验 RLE/Block 行数，返回列拥有解码后的数值 optional。
ProjectionColumn decode_numeric_block(std::string_view base64, std::size_t positions)
{
    if (positions > max_positions) {
        throw std::invalid_argument("Trino numeric Block position limit exceeded");
    }
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    auto column = read_projection_column(bytes, positions);
    if (!bytes.empty() || std::holds_alternative<VarcharColumn>(column)) {
        throw std::invalid_argument("Expected one Trino numeric Block");
    }
    return column;
}

// 解码单列单值 VARCHAR Block，并把 optional 字符串提升为调用方可长期持有的 string。
std::optional<std::string> decode_variable_block(std::string_view base64)
{
    auto values = decode_variable_block(base64, 1);
    return std::move(values.front());
}

// 解码多行 VARCHAR Block。返回 vector 中的字符串是独立副本，不借用 base64 解码内存。
std::vector<std::optional<std::string>> decode_variable_block(std::string_view base64, std::size_t positions)
{
    if (positions > max_positions) {
        throw std::invalid_argument("Trino variable Block position limit exceeded");
    }
    const auto decoded = decode_block_base64(base64);
    std::string_view bytes(decoded);
    const auto column = read_projection_column(bytes, positions);
    const auto* values = std::get_if<VarcharColumn>(&column);
    if (!values || !bytes.empty()) {
        throw std::invalid_argument("Expected one Trino variable-width Block");
    }
    std::vector<std::optional<std::string>> result;
    result.reserve(positions);
    for (const auto value : *values) {
        result.emplace_back(value ? std::optional<std::string>(*value) : std::nullopt);
    }
    return result;
}

// 读取指定行的固定宽度数值并统一为 Int128。NULL 返回 nullopt，非数值列抛协议错误。
std::optional<Int128> numeric_value(const ProjectionColumn& column, std::size_t row)
{
    return std::visit([&](const auto& values) -> std::optional<Int128> {
        using Value = typename std::decay_t<decltype(values)>::value_type::value_type;
        const auto& value = values.at(row);
        if (!value) {
            return std::nullopt;
        }
        if constexpr (std::is_same_v<Value, Int128>) {
            return *value;
        } else if constexpr (std::is_integral_v<Value>) {
            return Int128{*value < 0 ? -1 : 0, static_cast<std::uint64_t>(*value)};
        } else {
            throw std::invalid_argument("Expected a fixed-width numeric value");
        }
    }, column);
}

// 编码单列 BIGINT Page 的热路径，避免先构造多列 vector。
std::string encode_bigint_page(const BigintColumn& values)
{
    // 保留单列热路径，避免把已有列复制成一页。
    if (values.size() > max_positions) {
        throw std::invalid_argument("Trino BIGINT page exceeds the component position limit");
    }
    std::string body;
    append(body, 1, 4);
    append_column(body, values);
    return wrap_page(std::move(body), values.size());
}

// 解码并校验只含一个 BIGINT 通道的 Page，移动返回该列。
BigintColumn decode_bigint_page(std::string_view bytes)
{
    auto columns = decode_bigint_columns(bytes);
    if (columns.size() != 1) {
        throw std::invalid_argument("Expected one Trino BIGINT channel");
    }
    return std::move(columns.front());
}

// 把多个单列 BIGINT Page 编码为 Trino 多 Page framing。checksum 控制 XXH64 校验。
std::string encode_bigint_pages(const std::vector<BigintColumn>& pages, bool checksum)
{
    std::vector<std::string> serialized;
    serialized.reserve(pages.size());
    for (const auto& page : pages) {
        serialized.push_back(encode_bigint_page(page));
    }
    return frame_serialized_pages(serialized, checksum);
}

// 为多页响应写入 magic、摘要、页数和连续 Page 载荷。摘要覆盖全部 Page，不覆盖 framing 头。
// 总载荷超过响应上限时失败；checksum=false 时写入固定占位摘要。
std::string frame_serialized_pages(const std::vector<std::string>& pages, bool checksum)
{
    std::string payload;
    for (const auto& serialized : pages) {
        if (serialized.size() > max_response_bytes - serialized_pages_header_bytes - payload.size()) {
            throw std::invalid_argument("Trino pages response exceeds the component byte limit");
        }
        payload += serialized;
    }
    std::string body;
    append(body, pages_magic, 4);
    append(body, pages_checksum(payload, checksum), 8);
    append(body, pages.size(), 4);
    body += payload;
    return body;
}

// 校验多页 framing 并切出每个独立 Page。返回的 string_view 仍指向 body，调用方必须在 body 存活期间解码。
// 本函数只切分不复制 Page；checksum 不匹配、页数异常或尾随字节均抛协议错误。
std::vector<std::string_view> split_serialized_pages(std::string_view body, bool checksum)
{
    if (body.size() > max_response_bytes || read(body, 4) != pages_magic) {
        throw std::invalid_argument("Unsupported Trino pages response");
    }
    const auto expected_checksum = read(body, 8);
    const auto count = read(body, 4);
    constexpr std::size_t header_size = 12;
    if (count > body.size() / header_size || expected_checksum != pages_checksum(body, checksum)) {
        throw std::invalid_argument("Invalid Trino pages count or checksum");
    }
    std::vector<std::string_view> pages;
    pages.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        auto probe = body;
        read(probe, 8);
        const auto payload_size = read(probe, 4);
        if (payload_size > probe.size()) {
            throw std::invalid_argument("Truncated Trino page payload");
        }
        pages.push_back(take(body, header_size + payload_size));
    }
    if (!body.empty()) {
        throw std::invalid_argument("Unexpected bytes after Trino pages");
    }
    return pages;
}

// 切分并逐页解码为多通道 BIGINT Page；用于调用方需要检查每页布局的路径。
std::vector<BigintPage> decode_bigint_column_pages(std::string_view body, bool checksum)
{
    const auto serialized = split_serialized_pages(body, checksum);
    std::vector<BigintPage> pages;
    pages.reserve(serialized.size());
    for (const auto page : serialized) {
        pages.push_back(decode_bigint_columns(page));
    }
    return pages;
}

// 切分多页响应并要求每页只有一个 BIGINT 通道，返回拥有列值的 vector。
std::vector<BigintColumn> decode_bigint_pages(std::string_view body, bool checksum)
{
    auto decoded = decode_bigint_column_pages(body, checksum);
    std::vector<BigintColumn> pages;
    pages.reserve(decoded.size());
    for (auto& page : decoded) {
        if (page.size() != 1) {
            throw std::invalid_argument("Expected one Trino BIGINT channel");
        }
        pages.push_back(std::move(page.front()));
    }
    return pages;
}

}
