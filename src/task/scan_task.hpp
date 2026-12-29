#pragma once

#include "exchange/broadcast_buffer.hpp"
#include "exchange/result_buffer.hpp"
#include "engine/temporary_table.hpp"
#include "iceberg/parquet_scan.hpp"
#include "protocol/bigint_page.hpp"
#include "task/bigint_join.hpp"
#include "task/decimal_sum.hpp"
#include "task/final_aggregation_pipeline.hpp"
#include "task/grouped_aggregation.hpp"
#include "task/ordered_projection.hpp"
#include "task/resource_limit.hpp"
#include "task/scan_aggregation_pipeline.hpp"
#include "task/split_queue.hpp"

#include <chrono>
#include <exception>
#include <filesystem>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

struct _duckdb_database;

namespace xduckdb::task {

// Task 对外可观测状态。只有四个终态允许资源释放和最终 TaskInfo 发布。
enum class ScanState { waiting_for_input, running, ready_for_remote, waiting_for_scan, waiting_for_source,
                       blocked_on_output, draining, finished, canceled, aborted, failed };

// 只有 finished/canceled/aborted/failed 是不可再调度的终态；running 和 blocked 等状态仍需后续推进。
inline bool terminal(ScanState state)
{
    return state == ScanState::finished || state == ScanState::canceled ||
           state == ScanState::aborted || state == ScanState::failed;
}

// 一次远端取页的协议结果。page 为空表示正常空轮询或可重试传输失败，不表示 EOS。
// 成功页的 body 已归 RemotePage 所有；调用方可在释放 state lock 后写入 RemotePageStream。
// retry_reason 保存脱敏后的重试类别；retry_instance 非空时要求后续使用新的生产者实例。
struct RemotePage {
    std::string instance;
    std::uint64_t next_token;
    bool complete;
    std::string body;
};

struct RemoteFetch {
    // page 有值时承载一次协议响应；nullopt 可表示正常空轮询，也可携带可重试传输原因。
    std::optional<RemotePage> page;
    // 脱敏后的重试类别，仅用于诊断和退避；空字符串表示没有可分类的传输失败。
    std::string retry_reason;
    // 可重试响应携带的新实例；空字符串表示继续使用当前实例和 token。
    std::string retry_instance{};
};

using FetchRemote = std::function<RemoteFetch(const protocol::RemoteSplit&, std::uint64_t, std::string_view)>;

using TaskTime = std::optional<std::chrono::steady_clock::time_point>;
inline constexpr std::size_t max_timed_exchange_inputs = 16;

struct ExchangeInputTiming {
    // 单个 RemoteSplit 的请求、响应、输入和 EOS 时间线；时间点为空表示对应阶段未发生。
    std::string producer;
    std::uint32_t buffer;
    TaskTime available;
    TaskTime first_request;
    TaskTime first_response;
    TaskTime first_input;
    TaskTime last_input;
    TaskTime eos;
    std::uint64_t accepted_bytes = 0;
    std::uint64_t accepted_pages = 0;
};

struct ScanTiming {
    // Task 级执行计时。各阶段时间可重叠或累计，不能直接相加当作墙钟耗时。
    // 向量只保留有界诊断样本；超过 max_timed_exchange_inputs 的来源只累计截断标记。
    std::chrono::nanoseconds parquet{0};
    std::chrono::nanoseconds partition_encode{0};
    std::chrono::nanoseconds fetch{0};
    std::chrono::nanoseconds join_step{0};
    engine::RemotePageWork remote_page_work;
    std::uint64_t fetch_attempts = 0;
    std::uint64_t fetch_empty = 0;
    std::uint64_t fetch_retries = 0;
    // 只统计具备广播过滤条件的 split，区分打开时键已收齐和按原路径扫描的情况。
    std::uint64_t probe_splits = 0;
    std::uint64_t filtered_probe_splits = 0;
    std::uint64_t paired_scans = 0;
    TaskTime first_probe;
    std::optional<std::chrono::steady_clock::time_point> fetch_started;
    TaskTime prefetch_started;
    std::optional<std::chrono::steady_clock::time_point> first_input;
    std::optional<std::chrono::steady_clock::time_point> last_input;
    TaskTime first_output;
    std::vector<TaskTime> partition_first_output;
    std::vector<exchange::ResultAcknowledgements> partition_acknowledgements;
    std::vector<ExchangeInputTiming> inputs;
    bool inputs_truncated = false;
};

// 单个 Task 的计划、split、执行器、输出缓冲和诊断状态。对象自身不持有 mutex；
// HTTP 层和调度层共用 TaskEntry::mutex，所有公开状态方法都由该锁串行保护。
// 计算线程调用 step() 时可以持有该锁执行本地 DuckDB/Parquet 工作，因此状态读取可能
// 等待锁或使用已发布快照；远端取页在 HTTP 等待期间释放锁，返回后重新取得锁。
// DuckDB 连接归此 Task 的计算路径，database 只提供进程级共享实例。
class ScanTask {
public:
    // 根据首个 TaskUpdate 绑定 PlanFragment，并应用其中的 split 和输出缓冲。
    // first_update 仅在构造调用期间有效；实现内部复制 Fragment 和 split 字段。
    // connection 归当前 Task 的计算路径所有，database 用于共享 DuckDB 实例。
    ScanTask(_duckdb_connection* connection, std::string catalog_id, std::filesystem::path warehouse,
             std::string_view first_update, std::size_t buffer_bytes, std::string task_id = {}, FetchRemote fetch = {},
             std::string s3_prefix = {}, _duckdb_database* database = nullptr, bool scan_aggregation = false,
             bool final_aggregation = false, bool join_pipeline = false, std::size_t hash_output_buffer_bytes = 0,
             bool exchange_prefetch = false, QueryMemoryLimit query_memory_limit = {},
             SplitQueueLimits split_queue_limits = {},
             std::unordered_set<std::uint32_t> initial_closed_buffers = {});
    // TaskUpdate 前到达的取消只保留终态，尚无计划、连接或数据缓冲。
    explicit ScanTask(ScanState state);
    // 释放 Task 拥有的 DuckDB 连接、算子状态和输出缓冲；调用方必须先停止调度并保证没有 step 或取页回调在执行。
    ~ScanTask();
    // 在首次绑定的计划上校验并应用 split 与输出缓冲更新。request 只在调用期间
    // 有效；重复 Fragment 必须与首包序列化内容一致，增量 split 按 sequence 去重。
    void update(std::string_view request);
    // 推进一次计算。返回等待远端输入或输出空间等状态时，由调度器安排重试。
    ScanState step();
    // 仅在 waiting_for_source 时登记，所有输入共享同一次调度，回调不得持有 Task。
    void wake_on_input(const std::function<void()>& wake);
    // 由 Exchange 取页线程调用。调用者持有状态锁，网络等待期间释放锁。
    void fetch_remote_page(std::unique_lock<std::mutex>& state_lock);
    // 返回传输失败后的建议重试间隔；成功空页不会累计无进展超时。
    std::chrono::milliseconds remote_retry_delay();
    // 判断当前输入是否允许提前取一页，用于分区 Join 的有界预取。
    bool can_prefetch();
    // 对分区 Join 的非等待输入最多保留一个未消费响应。页交给对应 Join source 后才推进 token。
    void prefetch_remote_page(std::unique_lock<std::mutex>& state_lock);
    // 读取默认输出缓冲。空页且 complete=false 表示暂时无数据，不表示 EOS。
    exchange::ReadResult results(std::uint64_t token, std::size_t max_bytes);
    // 确认默认缓冲中不超过 token 的页前缀并释放已消费数据。
    void acknowledge(std::uint64_t token);
    // 标记默认缓冲生产结束；已经发布的页仍允许消费者读取。
    void finish_results();
    // 释放 Task 计算和缓冲状态；abort=true 立即中止并标记 ABORTED，abort=false 走协作式 CANCELED。
    // 正在执行的 HTTP 请求返回后由 I/O 路径丢弃响应。
    void cancel(bool abort = false);
    // 记录资源限制失败并把 Task 收敛到 failed；message 只保存脱敏、可诊断的原因。
    void fail_resource(std::string message);
    // 将首个 Fragment 绑定阶段的拒绝收敛为可通过 TaskStatus 稳定读取的终态。
    void fail_plan_rejection(std::string message);
    // 保存执行阶段未分类异常的诊断信息，避免 TaskStatus 只剩固定的扫描失败文案。
    void fail_generic(std::string message);
    // 保存已由上游 TaskStatus 确认的 REMOTE_TASK_ERROR，防止下游次生异常改变错误分类。
    void fail_upstream_task(std::string message);
    // 保存 Coordinator 控制面租约超时形成的 ABANDONED_TASK，释放执行和页面资源。
    void fail_abandoned(std::string message);
    // 判断指定输出分区是否已经由当前 Task 配置；广播缓冲的分区编号也在此范围内。
    bool has_buffer(std::uint32_t partition) const;
    // 读取指定输出分区；未知分区或非法 token 由缓冲层按协议错误处理。
    exchange::ReadResult results(std::uint32_t partition, std::uint64_t token, std::size_t max_bytes);
    // 确认指定分区的页前缀；ACK 只回收连续且已被消费者越过的数据。
    void acknowledge(std::uint32_t partition, std::uint64_t token);
    // 结束指定分区生产，不主动销毁仍待读取的页面。
    void finish_results(std::uint32_t partition);
    // 读取 Task 状态快照；调用方需持有 Task 状态锁，HTTP 层只在锁内复制枚举和可发布字段。
    ScanState state() const { return state_; }
    // 返回默认分区缓冲当前保留的未确认页字节数，不包含已 ACK 或已回收前缀。
    std::size_t buffered_bytes() const;
    // 返回所有输出分区和广播消费者仍可能需要的页字节数，用于节点 Exchange 内存记账。
    std::size_t retained_page_bytes() const;
    // 返回已发布输出页的累计序列化字节数，包含后续可能已被消费者确认的页。
    std::uint64_t output_bytes() const { return output_bytes_; }
    // 返回已发布输出页的累计行数，统计口径与 Trino Page 行数一致。
    std::uint64_t output_rows() const { return output_rows_; }
    // 返回已关闭扫描与当前活动扫描合并后的物理输入快照。
    iceberg::ParquetInputMetrics physical_input_metrics() const;
    // 返回普通 Parquet Source 实际返回 Page 的累计逻辑载荷和位置数。
    // 扫描聚合下推及远端 Exchange 没有 Source Page 归因，因此不计入。
    iceberg::ParquetInputMetrics processed_input_metrics() const;
    // 返回当前 Worker 内部真实持有的 partitioned split 调度快照。
    // queued 包含 SplitQueue 和已弹出但尚未开始扫描的 local_splits；running 包含当前
    // Parquet/聚合扫描或等待远端响应的输入。每个原生 split 对应一个 driver 计数，
    // Trino 标准 split weight 的 raw value 为 100；当前协议解析未读取自定义 weight。
    struct SplitSchedulerSnapshot {
        std::int64_t queued_drivers = 0;
        std::int64_t running_drivers = 0;
        std::int64_t queued_weight = 0;
        std::int64_t running_weight = 0;
    };
    SplitSchedulerSnapshot split_scheduler_snapshot() const;
    // 返回计划中已绑定的输入节点 ID。调用方必须持有 TaskEntry::mutex；
    // 视图指向 Task 内 plan_ 的字符串，生命周期不超过 ScanTask，且不能跨锁保存。
    std::vector<std::string_view> sources() const;
    bool input_complete() const { return splits_.input_complete(); }
    // 返回已由扫描聚合 pipeline 完成的 split 数，供 Runner 核对实际执行路径。
    std::uint64_t scan_aggregation_splits() const { return scan_aggregation_splits_; }
    // FINAL 聚合计划存在且远端输入管线已封口并完成。
    bool final_aggregation_finished() const { return final_aggregation_plan_ && remote_pipeline_finished_; }
    // 返回已绑定到单条 DuckDB pipeline 的 Join 数量。
    std::size_t pipeline_joins() const { return pipeline_joins_; }
    // Join pipeline 已绑定的聚合数量；没有可用 Join pipeline 时返回 0，避免把普通聚合误计入 pipeline 路径。
    std::size_t pipeline_aggregations() const
    {
        return pipeline_joins_ && join_pipeline_plan_ ? join_pipeline_plan_->aggregations : 0;
    }
    // PARTIAL 聚合是否已随 Join pipeline 完成；该标记只表示执行路径完成，不代表整个 Task 已输出结束。
    bool join_aggregation_finished() const
    {
        return pipeline_joins_ && join_pipeline_plan_ && join_pipeline_plan_->partial_aggregation;
    }
    // Join 输入侧聚合是否已完成，供 Runner 核对实际下推路径和 Task 收尾条件。
    bool join_input_aggregation_finished() const
    {
        return pipeline_joins_ && join_pipeline_plan_ && join_pipeline_plan_->aggregate_input;
    }
    // 返回已接受的远端 Page 响应体累计字节数，空响应和失败响应不计入。
    std::uint64_t remote_bytes() const { return remote_bytes_; }
    // 返回诊断计时引用。调用方必须持有 TaskEntry::mutex，引用不能跨锁保存，
    // 也不能在调用 step/update/fetch 后继续使用，因为这些方法会更新 timing_。
    const ScanTiming& timing() const { return timing_; }
    // 标记本次执行是否已捕获数值溢出；该诊断位用于稳定错误分类。
    bool numeric_overflow() const { return numeric_overflow_; }
    // 标记本次执行是否已捕获除零；该诊断位用于稳定错误分类。
    bool division_by_zero() const { return division_by_zero_; }
    // 返回连续传输无进展超时的脱敏诊断文本；空字符串表示未发生该类超时。
    const std::string& exchange_timeout() const { return exchange_timeout_; }
    // 返回资源失败的可诊断原因；空字符串表示没有资源失败。
    const std::string& resource_failure() const { return resource_failure_; }
    // 返回资源失败类别，HTTP 层据此映射 Trino 错误码。
    ResourceLimitExceeded::Kind resource_failure_kind() const { return resource_failure_kind_; }
    // 返回已识别但不支持的计划原因；该字段与普通请求合同错误分开保存。
    const std::string& plan_rejection() const { return plan_rejection_; }
    // 返回是否为控制面租约超时；HTTP 层据此映射 Trino ABANDONED_TASK。
    bool abandoned() const { return abandoned_; }
    // 返回 Task 执行失败的本地诊断摘要，不包含完整内部堆栈或凭据。
    const std::string& failure_message() const { return failure_message_; }
    // 返回已经 Task ID 和实例匹配核验的上游失败原因。
    const std::string& upstream_failure() const { return upstream_failure_; }
    // 返回输出缓冲类型的 Trino 线协议名称，供 TaskInfo 和诊断快照使用。
    const char* output_buffer_type() const;
    // 广播缓冲是否仍可登记迟到的输出版本；分区缓冲由固定布局管理。
    bool can_add_buffers() const { return broadcast_ && broadcast_->can_add_buffers(); }

private:
    struct ScanConnection;
    struct JoinExecution;
    struct GroupedRemoteAggregation;
    // 单个输出分区的生产队列和背压状态。buffer 保存已发布页，pending 保存尚未成功写入的编码页。
    struct Output {
        Output(std::size_t capacity, std::size_t page_limit) : buffer(capacity), limit(page_limit) {}
        exchange::ResultBuffer buffer;
        // 单页序列化上限；超过该值的完整页仍允许发布，但后续批次需按字节阈值拆分。
        std::size_t limit;
        // 已编码但还未进入 ResultBuffer 的页；ResultBuffer 容量不足时保留到下一次 flush。
        struct Page {
            std::string bytes;
            std::size_t rows;
        };
        std::deque<Page> pending;
        // 生产端是否已 finish；closed 只表示本 Task 不再向该分区追加页，不代表消费者已读完。
        bool closed = false;
    };
    // 一个 RemoteSplit 在当前 Task 中的取页游标、实例身份和重试计时。
    // token 是下一次请求位置，instance 随生产者 Task 重试更新；网络请求期间不持有 Task 锁。
    struct RemoteInput {
        protocol::RemoteSplit split;
        // Join 执行器使用的左右侧标记，仅用于选择消费路径和诊断。
        bool left = false;
        std::uint64_t token = 0;
        // 最近一次成功响应核验出的生产者实例；空值表示尚未建立实例。
        std::string instance;
        // 连续传输失败的起点；成功响应清空，超过无进展阈值后转换为 Task 失败。
        std::optional<std::chrono::steady_clock::time_point> transport_failure_since;
        // 退避后的最早重试时间，调度器不得提前发起请求。
        std::chrono::steady_clock::time_point retry_at{};
        // 该输入在专用 Join 执行器中的通道或侧别索引。
        std::size_t join_index = 0;
        // ScanTiming.inputs 的诊断槽位；超过上限后允许为空并截断明细。
        std::optional<std::size_t> timing_index;
        // 多路分组远端聚合中的输入槽位；普通 RemoteSource 不使用。
        std::optional<std::size_t> grouped_input;
    };
    // 一次后台取页尝试的结果及异常。failure 保存可跨锁传递的异常，由 Task 在锁内统一分类。
    struct RemoteResponse {
        RemoteInput input;
        RemoteFetch fetch;
        std::exception_ptr failure;
        TaskTime fetched_at;
    };
    // 按已绑定索引取得 Join 执行对象；调用方必须持有 Task 状态锁，索引生命周期由计划和 Task 保证。
    BigintJoin& join_at(std::size_t index);
    // 选择当前算子仍需要且已到重试时间的远端输入；没有可立即处理项时返回最早重试输入或 end。
    std::deque<RemoteInput>::iterator next_remote();
    // 为分区 Join 选择尚未等待、已到重试时间且当前没有预取响应的非广播输入。
    std::deque<RemoteInput>::iterator next_prefetch();
    // 取出输入并在网络 I/O 前释放 state_lock；返回时重新持有锁，响应所有权由 RemoteResponse 带走。
    RemoteResponse fetch_input(std::deque<RemoteInput>::iterator input, TaskTime& started,
                               std::unique_lock<std::mutex>& state_lock);
    // 结算本次取页耗时和首个响应时间；空响应或传输异常不记为已接受输入。
    void finish_fetch(const RemoteResponse& result, TaskTime& started);
    // 按实际响应体和 token 增量记录交换输入字节、页数与首末响应时序。
    void record_remote_input(const RemoteInput& input, const RemotePage& response, std::size_t body_size);
    // 登记一个 Producer/Buffer 输入的诊断槽位；重复输入复用同一槽位，超过上限时截断明细但不阻断执行。
    std::optional<std::size_t> register_exchange_input(const protocol::RemoteSplit& input);
    // 记录首个输出页的生产时间；partition 为空时记录 Task 级时间，否则记录指定输出分区。
    void record_first_output(TaskTime* partition);
    // 根据 Join 索引、左右输入和计划宽度推导输出通道号，供诊断和页布局校验使用。
    static std::size_t join_channel(const RemoteInput& input);
    // 推进单条 DuckDB Join pipeline；等待、输出和终态转换仍由 ScanState 对外表达。
    ScanState step_join_pipeline();
    // 消费 Join pipeline 的一批投影行并发布到对应输出缓冲。
    ScanState consume_join_output(const iceberg::ProjectedRows& rows);
    // 处理已取回的 RemoteSource 页，推进 DuckDB 输入、聚合和输出发布。
    ScanState consume_remote();
    // 校验并打开一个本地 Iceberg split，创建对应 DuckDB 扫描或聚合管线；异常保持由 step 统一收口。
    void open_scan(iceberg::Split split, std::int64_t weight);
    // 关闭当前本地扫描或聚合 pipeline，并清除对应的在途权重。
    void close_active_scan();
    // 读取并编码下一批多类型投影列；nullopt 表示当前 split 已读完。
    std::optional<iceberg::ProjectedRows> read_scan_columns(std::size_t limit);
    // 读取并编码下一批历史 BIGINT 扫描页；该路径保留给旧计划和字节对照测试。
    std::optional<protocol::BigintPage> read_scan_bigints();
    // 累加一批 BIGINT 列的全局和分组状态；溢出由现有错误分类逻辑统一处理。
    void sum_rows(const protocol::BigintColumn& rows);
    // 累加单个可空 BIGINT；NULL 不计入总和，溢出写入诊断状态。
    void add_sum(std::optional<std::int64_t>& sum, std::optional<std::int64_t> value);
    // 将一批 BIGINT 行写入分组聚合状态，键值和空值语义与 Trino 计划保持一致。
    void group_rows(const protocol::BigintPage& page);
    // 把已完成分组的聚合结果编码并发布；调用后可清空本轮分组中间状态。
    void publish_groups();
    // 消费旧 BIGINT 扫描路径的一页数据，完成过滤、聚合或直接输出。
    void consume_bigint_scan(const protocol::BigintPage& page);
    // 按 ScanDomain 和可选表达式选择行并投影指定通道。
    // 返回值拥有定长列和行索引，但 VARCHAR 视图可能借用输入 rows 或当前 DuckDB chunk；
    // 调用方必须在源数据和当前 step 周期内编码或复制，不能跨推进保存。
    static iceberg::ProjectedRows filter_rows(const iceberg::ProjectedRows& rows,
                                               const std::optional<plan::ScalarExpression>& filter,
                                               const std::vector<plan::ScanDomain>& constraints = {},
                                               const std::vector<std::size_t>& channels = {});
    // 应用当前 Task 计划中的本地过滤条件；返回值持有新的列和行集合，输入 chunk 视图不需要跨调用保留。
    iceberg::ProjectedRows filter_scan(const iceberg::ProjectedRows& rows) const;
    // 按投影绑定生成输出列；无表达式绑定时生成 Trino unique row ID。
    // 直通列和表达式结果可能借用输入视图，调用方必须在当前 chunk 生命周期内完成 Page 编码。
    iceberg::ProjectedRows project_rows(const iceberg::ProjectedRows& rows,
                                        const std::vector<plan::ProjectionBinding>& bindings);
    // 把 BIGINT Page 转为输出 Page 并写入缓冲；调用方持有 Task 状态锁，页内容在函数内复制。
    void publish_rows(const protocol::BigintPage& page);
    // 将 DuckDB 投影批次编码为 Trino Page 并发布；字符串视图仅在本次编码期间有效。
    void publish_projection(const iceberg::ProjectedRows& rows);
    // 输出有序归并的下一批结果；返回 false 表示当前没有可发布批次，调用方稍后继续推进输入。
    bool publish_ordered();
    // 把已编码但尚未写入缓冲的 Page 刷入 ResultBuffer；缓冲背压时保留待发页并返回 false。
    bool flush_pages();
    // 进入输出收尾：广播缓冲标记结束并尝试结算，普通缓冲向消费者发布 EOS；可能停在 draining 等待广播消费者。
    ScanState finish_output();
    // 释放扫描、Pipeline、远端响应、临时表和结果缓冲等执行资源；调用方必须持有 Task 状态锁。
    void release();
    // 当最终广播配置到达且所有消费者关闭时，按是否已完成生产把 Task 置为 finished 或 canceled。
    void settle_broadcast();
    _duckdb_connection* connection_;
    _duckdb_database* database_;
    QueryMemoryLimit query_memory_limit_;
    std::string catalog_id_;
    std::filesystem::path warehouse_;
    plan::BigintScanPlan plan_;
    SplitQueue splits_;
    std::optional<std::uint64_t> remaining_rows_;
    std::vector<std::unique_ptr<Output>> results_;
    std::vector<std::uint64_t> closed_tokens_;
    std::optional<exchange::BroadcastBuffer> broadcast_;
    std::string task_id_;
    FetchRemote fetch_;
    std::string s3_prefix_;
    std::unique_ptr<ScanConnection> scan_connection_;
    std::unique_ptr<iceberg::ParquetScan> scan_;
    std::optional<ScanAggregationPlan> scan_aggregation_plan_;
    std::optional<iceberg::ParquetQuery> parquet_filter_;
    std::unique_ptr<ScanAggregationPipeline> scan_aggregation_;
    std::uint64_t scan_aggregation_splits_ = 0;
    std::optional<FinalAggregationPlan> final_aggregation_plan_;
    std::unique_ptr<engine::RemoteQueryPipeline> remote_pipeline_;
    bool remote_pipeline_finished_ = false;
    std::optional<JoinPipelinePlan> join_pipeline_plan_;
    std::unique_ptr<ScanConnection> broadcast_connection_;
    std::vector<std::unique_ptr<engine::TemporaryTable>> broadcast_inputs_;
    engine::BroadcastKeys materialized_keys_;
    std::shared_ptr<const engine::BroadcastMask> probe_mask_;
    std::optional<std::uint64_t> probe_yield_at_fetch_;
    std::vector<bool> scalar_broadcast_seen_;
    std::unique_ptr<JoinPipeline> join_pipeline_;
    std::size_t pipeline_joins_ = 0;
    std::vector<std::unique_ptr<JoinExecution>> joins_;
    std::size_t next_join_ = 0;
    std::unique_ptr<OrderedProjection> ordered_projection_;
    std::unique_ptr<GroupedAggregation> grouped_aggregation_;
    std::vector<std::unique_ptr<GroupedRemoteAggregation>> grouped_remote_aggregations_;
    std::size_t next_grouped_input_ = 0;
    std::unique_ptr<GroupedAggregation> upstream_aggregation_;
    std::unique_ptr<GroupedAggregation> intermediate_aggregation_;
    std::unique_ptr<GroupedAggregation> finalize_local_aggregation_;
    std::uint64_t unique_id_prefix_ = 0;
    std::uint64_t next_unique_id_ = 0;
    std::deque<RemoteInput> remotes_;
    std::optional<RemoteResponse> remote_response_;
    std::optional<RemoteResponse> prefetched_response_;
    std::optional<std::size_t> prefetch_channel_;
    std::chrono::steady_clock::time_point prefetch_retry_at_{};
    const bool exchange_prefetch_;
    std::deque<protocol::IcebergSplit> local_splits_;
    std::int64_t active_local_weight_ = 0;
    std::int64_t active_local_splits_ = 0;
    std::unordered_set<std::optional<std::int64_t>> distinct_;
    std::unordered_map<std::optional<std::int64_t>, std::optional<std::int64_t>> groups_;
    std::optional<std::int64_t> sum_;
    DecimalSum decimal_sum_;
    bool sum_published_ = false;
    bool numeric_overflow_ = false;
    bool division_by_zero_ = false;
    ResourceLimitExceeded::Kind resource_failure_kind_ = ResourceLimitExceeded::Kind::worker_memory;
    std::string exchange_timeout_;
    std::string resource_failure_;
    std::string plan_rejection_;
    std::string failure_message_;
    std::string upstream_failure_;
    bool abandoned_ = false;
    bool pending_ = false;
    std::deque<Output::Page> arbitrary_pages_;
    std::size_t arbitrary_bytes_ = 0;
    std::size_t output_budget_;
    iceberg::ParquetInputMetrics active_input_metrics() const;
    void accumulate_input_metrics(const iceberg::ParquetInputMetrics& metrics);
    std::uint64_t output_bytes_ = 0;
    std::uint64_t output_rows_ = 0;
    std::uint64_t remote_bytes_ = 0;
    std::uint64_t physical_input_bytes_ = 0;
    std::uint64_t physical_input_rows_ = 0;
    std::uint64_t processed_input_bytes_ = 0;
    std::uint64_t processed_input_rows_ = 0;
    std::chrono::nanoseconds physical_input_read_time_{0};
    ScanTiming timing_;
    ScanState state_ = ScanState::waiting_for_input;
};

}
