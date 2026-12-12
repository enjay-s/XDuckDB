"""从 Linux Worker 进程读取实际加载的 DuckDB 库身份。"""

import os
from pathlib import Path
import re

from run_local_iceberg import sha256


def loaded_duckdb_sha256(pid):
    """通过 /proc/pid/maps 找到唯一映射的 libduckdb，并用同一 inode 打开路径计算 SHA256，防止目录项替换或已删除库造成身份误判。"""
    proc = Path("/proc") / str(pid)
    mapped = set()
    with (proc / "maps").open(encoding="utf-8", errors="surrogateescape") as mappings:
        for line in mappings:
            fields = line.split(maxsplit=5)
            if len(fields) != 6:
                continue
            device, inode, path = fields[3], fields[4], fields[5].rstrip("\n")
            if path.startswith("/") and re.fullmatch(r"libduckdb\.so(?:\.[0-9]+)*(?: \(deleted\))?", Path(path).name):
                mapped.add((device, int(inode), path))
    if len(mapped) != 1:
        raise RuntimeError(f"Expected one mapped DuckDB library, found {len(mapped)}")

    device, inode, path = mapped.pop()
    if path.endswith(" (deleted)"):
        raise RuntimeError("Mapped DuckDB library has been unlinked")
    major, minor = (int(field, 16) for field in device.split(":"))
    with (proc / "root" / path.lstrip("/")).open("rb") as library:
        before = os.fstat(library.fileno())
        if (os.major(before.st_dev), os.minor(before.st_dev), before.st_ino) != (major, minor, inode):
            raise RuntimeError("Mapped DuckDB library differs from the file at its path")
        # 用打开的 inode 计算哈希。目录项被替换时，不能误读成另一份库。
        digest = sha256(Path("/proc/self/fd") / str(library.fileno()))
        after = os.fstat(library.fileno())
        if (after.st_size, after.st_mtime_ns, after.st_ctime_ns) != (
                before.st_size, before.st_mtime_ns, before.st_ctime_ns):
            raise RuntimeError("Mapped DuckDB library changed while reading its digest")
    return digest
