#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 3 ]]; then
    printf '用法: %s <Trino 484 lib 目录> <组件测试程序> <证据输出目录>\n' "$0" >&2
    exit 2
fi

oracle_lib=$1
native_test=$2
output_dir=$3
script_dir=$(cd -- "$(dirname -- "$0")" && pwd)

shopt -s nullglob
main_jar=("$oracle_lib"/trino-main-484.jar "$oracle_lib"/io.trino_trino-main-484.jar)
spi_jar=("$oracle_lib"/trino-spi-484.jar "$oracle_lib"/io.trino_trino-spi-484.jar)
[[ -f ${main_jar[0]} || -f ${main_jar[1]} ]]
[[ -f ${spi_jar[0]} || -f ${spi_jar[1]} ]]
mkdir -p -- "$output_dir"
java --add-modules=jdk.incubator.vector -cp "$oracle_lib/*" "$script_dir/Trino484PageOracle.java" \
    write "$output_dir/java.page"
"$native_test" "$output_dir/java.page" "$output_dir/native.page"
java --add-modules=jdk.incubator.vector -cp "$oracle_lib/*" "$script_dir/Trino484PageOracle.java" \
    verify "$output_dir/native.page"
cmp -- "$output_dir/java.page" "$output_dir/native.page"
cmp -- "$output_dir/java.page.response" "$output_dir/native.page.response"
cmp -- "$output_dir/java.page.partitions" "$output_dir/native.page.partitions"
cmp -- "$output_dir/java.page.composite-partitions" "$output_dir/native.page.composite-partitions"
cmp -- "$output_dir/java.page.columns" "$output_dir/native.page.columns"
cmp -- "$output_dir/java.page.columns.response" "$output_dir/native.page.columns.response"
cmp -- "$output_dir/java.page.varchar" "$output_dir/native.page.varchar"
cmp -- "$output_dir/java.page.typed" "$output_dir/native.page.typed"
cmp -- "$output_dir/java.page.boolean" "$output_dir/native.page.boolean"
cmp -- "$output_dir/java.page.decimal-final" "$output_dir/native.page.decimal-final"
cmp -- "$output_dir/java.page.average-states" "$output_dir/native.page.average-states"
cmp -- "$output_dir/java.page.average-final" "$output_dir/native.page.average-final"
