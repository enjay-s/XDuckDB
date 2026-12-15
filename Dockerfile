FROM ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential ca-certificates cmake curl libssl-dev ninja-build patch python3 && \
    rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY Dockerfile .dockerignore LICENSE THIRD_PARTY_NOTICES.md ./
COPY cmake cmake
COPY src src
COPY third_party/duckdb third_party/duckdb
COPY tests/runtime_build_materials.py tests/final_image_runtime_sbom_gate.py tests/
ARG BUILD_JOBS=2
RUN test "$BUILD_JOBS" -ge 1 && test "$BUILD_JOBS" -le 20 && \
    DUCKDB_COMMIT=d54cbbe3df17e8e5ce68312f483b4155836112aa \
      cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF && \
    CMAKE_BUILD_PARALLEL_LEVEL="$BUILD_JOBS" \
      cmake --build build --target xduckdb-local-worker --parallel "$BUILD_JOBS"
RUN curl -fsSL --retry 3 \
      https://extensions.duckdb.org/v2.0.0/linux_amd64/httpfs.duckdb_extension.gz \
      -o /tmp/httpfs.duckdb_extension.gz && \
    echo 'ee6c7d7e60a5da1b6f6bf6156b4298b55ddce0496a5bfe628bd6ab6d47eb8e3e  /tmp/httpfs.duckdb_extension.gz' | sha256sum -c - && \
    gzip -dk /tmp/httpfs.duckdb_extension.gz

FROM build AS build-materials
ARG BUILD_JOBS=2
ARG SOURCE_SNAPSHOT_SHA256
# 快照是公开源码身份材料，体积可超过 BuildKit secret 上限；仅材料目标需要该上下文。
COPY build-context/source-snapshot.json /build-context/source-snapshot.json
RUN for mode in --dry-run --apply; do \
      PYTHONDONTWRITEBYTECODE=1 python3 tests/runtime_build_materials.py measure \
        --source-root /src --build-dir /src/build \
        --snapshot /build-context/source-snapshot.json --snapshot-sha256 "$SOURCE_SNAPSHOT_SHA256" \
        --httpfs-gzip /tmp/httpfs.duckdb_extension.gz \
        --httpfs-output /tmp/httpfs.duckdb_extension --build-jobs "$BUILD_JOBS" \
        --output-dir /src/build-materials "$mode" || exit "$?"; \
    done

FROM ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2 AS runtime-base
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get upgrade -y && \
    apt-get install -y --no-install-recommends ca-certificates libssl3t64 libstdc++6 && \
    rm -rf /var/lib/apt/lists/* && \
    install -d -o 65532 -g 65532 -m 0700 /var/lib/xduckdb/spill
COPY --from=build /src/build/xduckdb-local-worker /usr/local/bin/xduckdb-local-worker
COPY --from=build /src/build/third_party/duckdb/src/libduckdb.so /usr/local/lib/libduckdb.so
COPY --from=build /tmp/httpfs.duckdb_extension /usr/local/lib/httpfs.duckdb_extension
COPY --from=build /src/LICENSE /usr/share/licenses/xduckdb/LICENSE
COPY --from=build /src/THIRD_PARTY_NOTICES.md /usr/share/licenses/xduckdb/THIRD_PARTY_NOTICES.md
COPY --from=build /src/third_party/duckdb/LICENSE /usr/share/licenses/duckdb/LICENSE
RUN ldconfig
ENV XDUCKDB_HTTPFS_EXTENSION=/usr/local/lib/httpfs.duckdb_extension
USER 65532:65532
ENTRYPOINT ["/usr/local/bin/xduckdb-local-worker"]

FROM runtime-base AS runtime-with-materials
COPY --from=build-materials /src/build-materials/ /usr/share/xduckdb/

# 默认构建与 Compose 保持不要求 Git 快照；供应链 CI 显式选择上面的材料目标。
FROM runtime-base AS runtime
