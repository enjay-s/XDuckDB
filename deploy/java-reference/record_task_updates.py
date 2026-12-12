"""记录本机 Java 基线的 Task 请求。只转发到同机显式放行的 Worker 端口。"""

import argparse
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
from threading import Lock
from urllib.parse import urlsplit


class Recorder(BaseHTTPRequestHandler):
    """本机回放代理，只允许配置的 loopback Worker 端口，记录脱敏后的 TaskUpdate，并透明转发其他 HTTP 请求。"""
    protocol_version = "HTTP/1.1"

    def do_CONNECT(self):
        """校验 CONNECT 目标必须是白名单 loopback 主机和端口，随后返回连接建立响应并保存本次隧道目标端口。"""
        target = urlsplit("//" + self.path)
        if (target.hostname != "127.0.0.1" or target.port not in self.server.worker_ports or
                target.username or target.path or target.query or target.fragment):
            self.send_error(400, "Expected a configured loopback Trino node")
            return
        self.worker_port = target.port
        self.send_response_only(200, "Connection established")
        self.end_headers()
        self.close_connection = False

    def forward(self):
        """校验转发目标、路径和 8 MiB body 上限，转发请求并回传响应；POST TaskUpdate 同时写入脱敏记录。"""
        target = urlsplit(self.path)
        port = getattr(self, "worker_port", None)
        if target.scheme == "http" and target.hostname == "127.0.0.1":
            port = target.port
        if port not in self.server.worker_ports or not target.path.startswith("/"):
            self.send_error(400, "Expected a configured loopback Trino node")
            return
        path = target.path + ("?" + target.query if target.query else "")
        length = int(self.headers.get("Content-Length", "0"))
        if length < 0 or length > 8 * 1024 * 1024:
            self.send_error(413)
            return
        body = self.rfile.read(length) if length else None
        if self.command == "POST" and target.path.startswith("/v1/task/") and body:
            try:
                document = json.loads(body)
            except (ValueError, TypeError):
                document = None
            if isinstance(document, dict) and "splitAssignments" in document:
                self.record(document, target.path, port)

        excluded = {"connection", "proxy-connection", "transfer-encoding"}
        upstream = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
        try:
            upstream.request(self.command, path, body, {
                key: value for key, value in self.headers.items() if key.lower() not in excluded
            })
            response = upstream.getresponse()
            payload = response.read()
            self.send_response(response.status)
            for key, value in response.getheaders():
                if key.lower() not in excluded and key.lower() != "content-length":
                    self.send_header(key, value)
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
        finally:
            upstream.close()

    def record(self, document, path, port):
        # 捕获文件可能含查询输入，仅供自建 fixture 使用。凭据字段按合同清空。
        """记录一次命令、状态或证据到结构化结果文件。"""
        session = document.pop("session", None)
        if isinstance(session, dict):
            document["session"] = {key: session[key] for key in ("queryId",) if key in session}
        document["extraCredentials"] = {}
        # 保留空的 Iceberg FileIO 凭据容器，以免回放掩盖真实的协议结构。
        table_credentials = document.get("tableCredentials", {})
        document["tableCredentials"] = {
            source: credential for source, credential in table_credentials.items()
            if isinstance(credential, dict)
            and credential == {"@type": "iceberg:io.trino.plugin.iceberg.IcebergTableCredentials",
                               "fileIoProperties": {}, "storageCredentials": []}
        }
        document.pop("exchangeEncryptionKey", None)
        event = {"path": path, "worker_port": port, "request": document}
        with self.server.output_lock:
            with self.server.output.open("a") as output:
                output.write(json.dumps(event, separators=(",", ":")) + "\n")

    do_GET = forward
    do_POST = forward
    do_DELETE = forward

    def log_message(self, *_):
        """接收 HTTP 服务日志；测试替身通常静默或写入受控证据。"""
        pass


def main():
    """解析回放端口和 Worker 白名单，启动记录代理并把脱敏 TaskUpdate 写入指定捕获文件。"""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--worker-port", dest="workers", type=int, action="append", required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    with args.output.open("x"):
        pass
    with ThreadingHTTPServer(("127.0.0.1", args.port), Recorder) as server:
        server.worker_ports = set(args.workers)
        server.output = args.output
        server.output_lock = Lock()
        server.serve_forever()


if __name__ == "__main__":
    main()
