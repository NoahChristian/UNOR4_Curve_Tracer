#!/usr/bin/env bash
# Build and run the host behavior tests on a PC: the real sweep.cpp, link.cpp
# and runstore.cpp, compiled against tests/host/stubs and driven by a fake
# RA4M1.  Run from anywhere; needs g++ with C++17.
#
#   tests/host/build.sh            build and run every test
#   tests/host/build.sh -k NAME    run only tests whose name contains NAME
#   SYNTAX_ONLY=1 tests/host/build.sh   compile each file, link nothing
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${OUT:-$here/build}"
mkdir -p "$out"

CXX="${CXX:-g++}"
flags=(-std=gnu++17 -g -O0 -Wall -Wno-unused-function -Wno-unused-variable
       -Wno-unused-but-set-variable -Wno-format-truncation
       -I"$here/stubs" -I"$root/shared" -I"$root/esp32/esp32_host")

srcs=("$root/esp32/esp32_host/link.cpp"
      "$root/esp32/esp32_host/runstore.cpp"
      "$root/esp32/esp32_host/sweep.cpp"
      "$here/harness.cpp"
      "$here/fake_ra4m1.cpp"
      "$here/tests.cpp")

if [ "${SYNTAX_ONLY:-}" = 1 ]; then
  for s in "${srcs[@]}"; do
    [ -f "$s" ] || continue
    echo "== $(basename "$s")"
    "$CXX" "${flags[@]}" -fsyntax-only "$s" || true
  done
  exit 0
fi

objs=()
for s in "${srcs[@]}"; do
  o="$out/$(basename "${s%.cpp}").o"
  "$CXX" "${flags[@]}" -c "$s" -o "$o"
  objs+=("$o")
done
"$CXX" "${objs[@]}" -o "$out/hosttests"
"$out/hosttests" "$@"
