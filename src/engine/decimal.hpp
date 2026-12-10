#pragma once

#include "protocol/bigint_page.hpp"

namespace xduckdb::engine::decimal {

using protocol::Int128;
using Wide = __int128;
using UnsignedWide = unsigned __int128;

// 以下函数只处理未缩放 DECIMAL 整数和 Trino VARBINARY 状态中的 128 位补码。
// 调用方必须先校验精度、刻度和溢出合同，不把浮点舍入混入 DECIMAL 路径。
UnsignedWide bits(Int128 value);
// 从 Trino VARBINARY 中的 128 位补码位模式恢复 DECIMAL 整数，不解释为浮点。
Int128 from_bits(UnsignedWide value);
// 把无符号位模式转换为有符号 128 位值，供舍入和溢出检查使用。
Wide signed_value(Int128 value);
// 判断有符号高位表示是否处于 precision 个十进制位允许的绝对值范围。
bool fits_decimal(Int128 value, std::uint8_t precision);
// 按 Trino DECIMAL 除法扩展 scale_shift 位小数并做末位四舍五入；除数为零或结果超出 precision 时抛异常。
Int128 divide_decimal(Wide left, Wide right, std::uint8_t scale_shift, std::uint8_t precision);
// 把有符号 128 位中间结果收敛到 precision 允许的无缩放范围，溢出时抛 overflow_error。
Int128 checked_decimal(Wide value, std::uint8_t precision);
// 将定点值乘以 10^shift 扩展刻度；乘法溢出时抛异常，禁止回绕。
Wide rescale(Wide value, std::uint8_t shift);
// 将定点值除以 10^shift 缩小刻度，并按 Trino 一半向上的规则舍入；shift 为 0 时原样返回。
Wide reduce_scale(Wide value, std::uint8_t shift);
// 合并 value 与 carry（2^128 的倍数）后计算 count 个值的 DECIMAL 平均值，精度或进位溢出时抛异常。
Int128 rounded_average(Int128 value, std::int64_t carry, std::int64_t count, std::uint8_t precision);
// 将已完成类型合同的 DECIMAL 收敛到 BIGINT；超出 int64 范围时抛异常，不截断。
std::int64_t narrow_numeric(Int128 value);

}
