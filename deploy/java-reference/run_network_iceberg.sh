#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)

# 在独立用户和网络命名空间内建立三个地址，宿主网络无需配置网卡或路由。
unshare --user --map-root-user --net bash -s -- "$script_dir" "$@" <<'SETUP'
set -euo pipefail
script_dir=$1
shift

workers=()
cleanup() {
    if ((${#workers[@]})); then
        kill "${workers[@]}" 2>/dev/null || true
        wait "${workers[@]}" 2>/dev/null || true
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

ip link set lo up
ip link add xdw-bridge type bridge
ip address add 192.0.2.1/24 dev xdw-bridge
ip link set xdw-bridge up
base_namespace=$(readlink /proc/self/ns/net)

for worker in 2 3; do
    unshare --net sleep infinity &
    pid=$!
    workers+=("$pid")
    ready=false
    for ((attempt=0; attempt<50; ++attempt)); do
        if namespace=$(readlink "/proc/$pid/ns/net") && [[ $namespace != "$base_namespace" ]]; then
            ready=true
            break
        fi
        sleep 0.1
    done
    if [[ $ready != true ]]; then
        printf 'Worker 网络命名空间未就绪\n' >&2
        exit 1
    fi
    ip link add "xdw$worker" type veth peer name "worker$worker"
    ip link set "xdw$worker" master xdw-bridge
    ip link set "xdw$worker" up
    ip link set "worker$worker" netns "$pid"
    nsenter --target "$pid" --net ip link set lo up
    nsenter --target "$pid" --net ip address add "192.0.2.$worker/24" dev "worker$worker"
    nsenter --target "$pid" --net ip link set "worker$worker" up
done

# 测试地址只在本命名空间内可达。
export no_proxy="${no_proxy:-${NO_PROXY:-}},127.0.0.1,192.0.2.1,192.0.2.2,192.0.2.3"
export NO_PROXY="$no_proxy"
python3 "$script_dir/run_local_iceberg.py" "$@" \
    --native-hosts 192.0.2.1 192.0.2.2 192.0.2.3 --worker-netns-pids "${workers[@]}"
SETUP
