#pragma once

#include "task/scan_task.hpp"

namespace xduckdb::server {
class TrinoNode;
}

namespace xduckdb::exchange {

// 执行一次同步取页，校验上游实例和 token，收到 EOS 时关闭上游缓冲。
// 正常空页和可重试传输失败均由 Task 决定何时用原 token 重试，只有后者累计传输失败时间。
// 远端身份、协议不匹配或永久性错误通过异常终止该次 Task 执行。
// previous_instance 用于识别生产者 Task 已被重试替换；request_bytes 是单次响应上限。
// 返回值中的页拥有独立序列化内存，调用方可在锁外写入 RemotePageStream 或批次。
task::RemoteFetch fetch_remote(const server::TrinoNode& node, const protocol::RemoteSplit& split,
                               std::uint64_t token, std::string_view previous_instance, std::size_t request_bytes);

}
