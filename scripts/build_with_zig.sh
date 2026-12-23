#!/bin/sh
# Builds CriWeb with clang from `pip install ziglang`, so GCC 15 is not required.
#
#   ./scripts/build_with_zig.sh                  install into the current environment
#   ./scripts/build_with_zig.sh wheel [outdir]   build a wheel
#
# ZIG_TARGET selects the glibc baseline, e.g. x86_64-linux-gnu.2.28 (manylinux_2_28).
set -e
cd "$(dirname "$0")/.."
PY=$(command -v python)
"$PY" -m pip install ziglang
# pip builds in an isolated environment where the module is not visible: use the binary path
ZIG=$("$PY" -c 'import os, ziglang; print(os.path.join(os.path.dirname(ziglang.__file__), "zig"))')
tools=$(mktemp -d)
for pair in cc:cc c++:c++ ar:ar ranlib:ranlib; do
    flags=""
    case "${pair%:*}" in cc|c++) [ -n "$ZIG_TARGET" ] && flags="-target $ZIG_TARGET" ;; esac
    printf '#!/bin/sh\nexec "%s" %s %s "$@"\n' "$ZIG" "${pair#*:}" "$flags" > "$tools/zig-${pair%:*}"
    chmod +x "$tools/zig-${pair%:*}"
done
export CC="$tools/zig-cc" CXX="$tools/zig-c++"
set -- "${1:-install}" "${2:-dist}"
if [ "$1" = wheel ]; then
    "$PY" -m pip wheel . --no-deps -w "$2" \
        -C "cmake.define.CMAKE_AR=$tools/zig-ar" -C "cmake.define.CMAKE_RANLIB=$tools/zig-ranlib"
else
    "$PY" -m pip install . \
        -C "cmake.define.CMAKE_AR=$tools/zig-ar" -C "cmake.define.CMAKE_RANLIB=$tools/zig-ranlib"
fi
