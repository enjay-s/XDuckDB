// 远端排序、TopN 和合并排序执行器。
// 单页内存有显式预算，入选 TopN 的字符串会复制到 Page 自有 buffer，避免引用已释放输入页。

#include "task/ordered_projection.hpp"

#include "engine/query_memory.hpp"
#include "engine/temporary_table.hpp"
#include "task/resource_limit.hpp"

#include <algorithm>
#include <deque>
#include <stdexcept>
#include <type_traits>
#include <unordered_map>

namespace xduckdb::task {
namespace {

using namespace protocol;
using namespace plan;
using Mode = RemoteProjectionPlan::Mode;
constexpr std::size_t top_n_memory_limit = 16 * 1024 * 1024;
constexpr std::size_t merge_memory_limit = 32 * 1024 * 1024;
constexpr std::size_t max_merge_sources = 128;

struct Page {
    // 持有序列化 Page 并立即解码；buffer 与 columns 中的 string_view 共存。
    explicit Page(std::string_view wire) : buffer(wire), columns(decode_projection(buffer)),
        rows(std::visit([](const auto& values) { return values.size(); }, columns.front())) {}

    explicit Page(iceberg::ProjectedRows input) : columns(std::move(input.columns)), rows(input.count) {}

    // 复制 TopN 入选行；变长字符串复制到自有 buffer 后重绑视图。
    Page(const Page& input, std::size_t row)
        : columns(empty_projection(input.columns)), rows(1)
    {
        // TopN 只持有入选行。复制字符串后，页的生命周期与输入页无关。
        append_projection_row(columns, input.columns, row);
        std::size_t bytes = 0;
        for (const auto& column : columns) {
            if (const auto* strings = std::get_if<VarcharColumn>(&column); strings && strings->front()) {
                bytes += strings->front()->size();
            }
        }
        buffer.reserve(bytes);
        for (auto& column : columns) {
            if (auto* strings = std::get_if<VarcharColumn>(&column); strings && strings->front()) {
                const auto start = buffer.size();
                buffer.append(*strings->front());
                strings->front() = std::string_view(buffer.data() + start, buffer.size() - start);
            }
        }
    }

    // 估算该页仍占有的内存，包含 buffer、列容器和 optional 数值槽。
    std::size_t resident_bytes() const
    {
        return buffer.capacity() + sizeof(Page) + columns.capacity() * sizeof(ProjectionColumn) +
            rows * columns.size() * sizeof(std::optional<Int128>);
    }

    // 变长列引用 buffer，Page 须保持原地址直到最后一个行视图用完。
    std::string buffer;
    ProjectionPage columns;
    std::size_t rows;
};

struct Row {
    // Row 只保存页指针和行号，比较期间 Page 必须保持存活。
    const Page* page;
    std::size_t index;
};

template <typename Value>
// 比较两个可比较值，Int128 先比较 high 再比较 low。
int compare(const Value& left, const Value& right)
{
    if constexpr (std::is_same_v<Value, Int128>) {
        const auto high = compare(left.high, right.high);
        return high != 0 ? high : compare(left.low, right.low);
    } else {
        return (right < left) - (left < right);
    }
}

// 按 SortKey 顺序和 NULL 顺序判断 left 是否排在 right 前面。
bool precedes(const Row& left, const Row& right, const std::vector<SortKey>& keys)
{
    for (const auto& key : keys) {
        const auto& left_column = left.page->columns[key.channel];
        const auto& right_column = right.page->columns[key.channel];
        const auto result = std::visit([&](const auto& values) {
            const auto& a = values[left.index];
            const auto& b = std::get<std::decay_t<decltype(values)>>(right_column)[right.index];
            if (a && b) {
                const auto order = compare(*a, *b);
                return key.descending ? -order : order;
            }
            if (a.has_value() == b.has_value()) {
                return 0;
            }
            return a.has_value() == key.nulls_first ? 1 : -1;
        }, left_column);
        if (result != 0) {
            return result < 0;
        }
    }
    return false;
}

class OutputPage {
public:
    // 构造受字节上限约束的输出页，channels 决定最终投影顺序。
    OutputPage(std::size_t byte_limit, const std::vector<std::size_t>& channels)
        : limit_(byte_limit), channels_(channels) {}

    bool append(const Row& row)
    {
        if (count_ == 0) {
            columns_ = empty_projection(row.page->columns);
            bytes_ = 16 + 40 * columns_.size();
        }
        const auto bytes = projection_row_bytes(row.page->columns, row.index);
        if (count_ == 65536 || bytes_ > limit_ || bytes > limit_ - bytes_) {
            if (count_ == 0) {
                throw std::invalid_argument("Ordered Trino row cannot fit in the output buffer");
            }
            return false;
        }
        bytes_ += bytes;
        append_projection_row(columns_, row.page->columns, row.index);
        ++count_;
        return true;
    }

    std::optional<iceberg::EncodedProjection> finish() const
    {
        if (count_ == 0) {
            return std::nullopt;
        }
        ProjectionPage output;
        output.reserve(channels_.size());
        for (const auto channel : channels_) {
            output.push_back(columns_[channel]);
        }
        return iceberg::EncodedProjection{encode_projection(output, count_), count_};
    }

private:
    const std::size_t limit_;
    const std::vector<std::size_t>& channels_;
    std::size_t bytes_ = 0;
    std::size_t count_ = 0;
    ProjectionPage columns_;
};

}

struct OrderedProjection::State {
    explicit State(const RemoteProjectionPlan& plan, duckdb_database database, QueryMemoryLimit memory_limit)
        : mode(plan.mode), layout(plan.layout), keys(plan.ordering), output_channels(plan.output_channels),
          top_count(plan.top_count), database(database), memory_limit(memory_limit) {}

    struct Sort {
        Sort(duckdb_database database, const std::vector<BlockType>& layout, QueryMemoryLimit memory_limit)
        {
            if (!database || duckdb_connect(database, &connection) != DuckDBSuccess) {
                throw std::runtime_error("Could not open a DuckDB sort connection");
            }
            try {
                engine::apply_connection_operator_memory_limit(connection, memory_limit.operator_bytes);
                table.emplace(connection, "xduckdb_sort_input", layout);
            } catch (...) {
                duckdb_disconnect(&connection);
                throw;
            }
        }

        ~Sort()
        {
            stream.reset();
            table.reset();
            duckdb_disconnect(&connection);
        }

        duckdb_connection connection = nullptr;
        std::optional<engine::TemporaryTable> table;
        std::optional<engine::ProjectionStream> stream;
        std::optional<Page> page;
        std::size_t cursor = 0;
    };

    struct Stream {
        std::deque<std::unique_ptr<Page>> pages;
        std::size_t row = 0;
        bool finished = false;
    };

    auto better_page() const
    {
        return [this](const std::unique_ptr<Page>& left, const std::unique_ptr<Page>& right) {
            return precedes({left.get(), 0}, {right.get(), 0}, keys);
        };
    }

    std::optional<iceberg::EncodedProjection> external_sort(std::size_t limit)
    {
        if (!sort) return std::nullopt;
        if (!sort->stream) {
            sort->table->finish();
            sort->table.reset();
            std::string sql = "SELECT * FROM xduckdb_sort_input ORDER BY ";
            for (std::size_t index = 0; index < keys.size(); ++index) {
                if (index != 0) sql += ", ";
                const auto& key = keys[index];
                sql += engine::column_name(key.channel);
                sql += key.descending ? " DESC" : " ASC";
                sql += key.nulls_first ? " NULLS FIRST" : " NULLS LAST";
            }
            sort->stream.emplace(sort->connection, sql, layout);
        }
        if (!sort->page || sort->cursor == sort->page->rows) {
            sort->page.reset();
            auto batch = sort->stream->next();
            if (!batch) {
                sort.reset();
                return std::nullopt;
            }
            sort->page.emplace(std::move(*batch));
            sort->cursor = 0;
        }
        OutputPage output(limit, output_channels);
        while (sort->cursor < sort->page->rows && output.append({&*sort->page, sort->cursor})) {
            ++sort->cursor;
        }
        return output.finish();
    }

    std::optional<iceberg::EncodedProjection> next_top_rows(std::size_t limit)
    {
        if (!sorted) {
            std::sort_heap(pages.begin(), pages.end(), better_page());
            sorted = true;
        }
        OutputPage output(limit, output_channels);
        while (cursor < pages.size() && output.append({pages[cursor].get(), 0})) {
            ++cursor;
        }
        auto page = output.finish();
        if (cursor == pages.size()) {
            pages.clear();
        }
        return page;
    }

    void retain_top_rows(const Page& input)
    {
        if (sorted) {
            throw std::logic_error("Cannot add input after Trino TopN started output");
        }
        if (top_count == 0) {
            return;
        }
        const auto better = better_page();
        constexpr auto index_bytes = 2 * sizeof(std::unique_ptr<Page>);
        for (std::size_t row = 0; row < input.rows; ++row) {
            const bool full = pages.size() == top_count;
            if (full && !precedes({&input, row}, {pages.front().get(), 0}, keys)) {
                continue;
            }
            auto candidate = std::make_unique<Page>(input, row);
            const auto bytes = candidate->resident_bytes() + index_bytes;
            const auto evicted = full ? pages.front()->resident_bytes() + index_bytes : 0;
            if (bytes > top_n_memory_limit - (sort_bytes - evicted)) {
                throw ResourceLimitExceeded("Trino TopN exceeds the 16 MiB state limit");
            }
            if (full) {
                std::pop_heap(pages.begin(), pages.end(), better);
                pages.pop_back();
            }
            pages.push_back(std::move(candidate));
            std::push_heap(pages.begin(), pages.end(), better);
            sort_bytes = sort_bytes - evicted + bytes;
        }
    }

    std::optional<iceberg::EncodedProjection> merge(std::size_t limit)
    {
        // 页面用完时暂留所有权，直到输出页已复制完变长字段。
        std::vector<std::unique_ptr<Page>> consumed;
        OutputPage output(limit, output_channels);
        const auto finish = [&] {
            auto page = output.finish();
            for (const auto& source : consumed) {
                merge_bytes -= source->resident_bytes();
            }
            return page;
        };
        while (true) {
            Stream* first = nullptr;
            for (auto& [producer, stream] : streams) {
                if (stream.pages.empty()) {
                    if (!stream.finished) {
                        return finish();
                    }
                    continue;
                }
                if (!first || precedes({stream.pages.front().get(), stream.row},
                                       {first->pages.front().get(), first->row}, keys)) {
                    first = &stream;
                }
            }
            if (!first || !output.append({first->pages.front().get(), first->row})) {
                return finish();
            }
            if (++first->row == first->pages.front()->rows) {
                consumed.push_back(std::move(first->pages.front()));
                first->pages.pop_front();
                first->row = 0;
            }
        }
    }

    const Mode mode;
    const std::vector<BlockType> layout;
    const std::vector<SortKey> keys;
    const std::vector<std::size_t> output_channels;
    const std::size_t top_count;
    const duckdb_database database;
    QueryMemoryLimit memory_limit;
    std::unordered_map<std::string, Stream> streams;
    std::unique_ptr<Sort> sort;
    std::vector<std::unique_ptr<Page>> pages;
    std::size_t sort_bytes = 0;
    std::size_t merge_bytes = 0;
    std::size_t cursor = 0;
    bool sorted = false;
};

// 构造排序状态；TopN 和 merge 模式使用有界内存，普通排序可走 DuckDB 外部排序。
OrderedProjection::OrderedProjection(const RemoteProjectionPlan& plan, duckdb_database database,
                                      QueryMemoryLimit memory_limit)
    : state_(std::make_unique<State>(plan, database, memory_limit)) {}
OrderedProjection::~OrderedProjection() = default;

// 注册一个合并排序生产者，来源数量和重复生产者均受限制。
void OrderedProjection::add_source(const std::string& producer)
{
    if (state_->mode == Mode::merge &&
        (state_->streams.size() == max_merge_sources || !state_->streams.try_emplace(producer).second)) {
        throw std::invalid_argument("Invalid ordered Trino RemoteSource producer registration");
    }
}

// 接收并解码一个生产者 Page，按 TopN、merge 或本地外部排序路径处理。
void OrderedProjection::append(const std::string& producer, std::string_view bytes)
{
    auto page = std::make_unique<Page>(bytes);
    require_projection_layout(page->columns, state_->layout);
    if (page->rows == 0) {
        return;
    }
    if (state_->mode == Mode::top_n) {
        state_->retain_top_rows(*page);
        return;
    }
    if (state_->mode == Mode::merge) {
        const auto resident = page->resident_bytes();
        if (resident > merge_memory_limit - state_->merge_bytes) {
            throw ResourceLimitExceeded("Trino ordered merge exceeds the 32 MiB state limit");
        }
        state_->streams.at(producer).pages.push_back(std::move(page));
        state_->merge_bytes += resident;
        return;
    }
    if (state_->sorted) {
        throw std::logic_error("Cannot add input after the Trino local sort started output");
    }
    if (!state_->sort) {
        state_->sort = std::make_unique<State::Sort>(state_->database, state_->layout, state_->memory_limit);
    }
    state_->sort->table->append(page->columns);
}

// 标记某个合并排序生产者已经到达 EOS。
void OrderedProjection::finish(const std::string& producer)
{
    if (state_->mode == Mode::merge) {
        state_->streams.at(producer).finished = true;
    }
}

// 检查生产者是否还有可合并页；调度器据此决定是否继续取远端数据。
bool OrderedProjection::needs_input(const std::string& producer) const
{
    const auto it = state_->streams.find(producer);
    return it == state_->streams.end() || it->second.pages.empty();
}

// 产出下一批编码结果；不同模式分别进入 merge、TopN 或外部排序。
std::optional<iceberg::EncodedProjection> OrderedProjection::next(std::size_t byte_limit)
{
    if (state_->mode == Mode::merge) return state_->merge(byte_limit);
    if (state_->mode == Mode::top_n) return state_->next_top_rows(byte_limit);
    state_->sorted = true;
    return state_->external_sort(byte_limit);
}

}
