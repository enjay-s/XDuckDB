#pragma once

#include "plan/expression/model.hpp"
#include "plan/symbols.hpp"

namespace xduckdb::plan::detail {

struct ProjectionScope;

struct LikeFilter {
    ScanSymbol column;
    std::string pattern;
    std::optional<std::string> escape;
    bool negated;
};

// 校验已解析的 Trino 标量调用，再绑定普通函数或分派二元运算符。
ScalarExpression decode_scalar_call(yyjson_val* node, std::string_view type,
                                    const std::vector<ScanSymbol>& inputs, unsigned depth,
                                    const ProjectionScope* scope);

// 识别可由扫描或 Join 专用路径消费的 LIKE 谓词。
std::optional<LikeFilter> like_filter(yyjson_val* node);

}
