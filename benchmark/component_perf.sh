#!/usr/bin/env bash
# Build and run the same benchmark harness against a selected source tree.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
root=$(cd -- "${1:-$here/..}" && pwd)
shift || true
build=$(mktemp -d)
trap 'rm -rf -- "$build"' EXIT
"${CXX:-c++}" -std=c++20 -O3 -DNDEBUG -ffunction-sections -fdata-sections \
    -pthread -Wl,--gc-sections -DTINYWEB_PROJECT_ROOT="\"$root\"" -DBENCH_RESOURCES="\"$here/../resources\"" \
    -I"$root/buffer" -I"$root/http" -I"$root/log" -I"$root/server" \
    "$here/component_perf.cpp" "$root/src/httprequest.cpp" "$root/src/file_router.cpp" \
    "$root/src/httpresponse.cpp" "$root/src/staticfilecache.cpp" \
    "$root/src/log.cpp" "$root/src/buffer.cpp" -o "$build/component_perf"
"$build/component_perf" "$@"
