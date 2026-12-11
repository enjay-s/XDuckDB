FROM ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2 AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential ca-certificates cmake curl libssl-dev ninja-build patch python3 && \
    rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake cmake
COPY src src
COPY third_party/duckdb third_party/duckdb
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
    gzip -d /tmp/httpfs.duckdb_extension.gz

FROM ubuntu:24.04@sha256:261d8cb462e9e7dba34577fd5e443220b1d9cc650157958bbab4523a5c5124e2
RUN apt-get update && \
    DEBIAN_FRONTEND=noninteractive apt-get upgrade -y && \
    apt-get install -y --no-install-recommends ca-certificates libssl3t64 libstdc++6 && \
    rm -rf /var/lib/apt/lists/* && \
    install -d -o 65532 -g 65532 -m 0700 /var/lib/xduckdb/spill
COPY --from=build /src/build/xduckdb-local-worker /usr/local/bin/xduckdb-local-worker
COPY --from=build /src/build/third_party/duckdb/src/libduckdb.so /usr/local/lib/libduckdb.so
COPY --from=build /tmp/httpfs.duckdb_extension /usr/local/lib/httpfs.duckdb_extension
RUN ldconfig
ENV XDUCKDB_HTTPFS_EXTENSION=/usr/local/lib/httpfs.duckdb_extension
USER 65532:65532
ENTRYPOINT ["/usr/local/bin/xduckdb-local-worker"]
