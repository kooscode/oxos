#!/bin/sh
# Build and run the host unit tests of the OXOS core runtime (tests/unit/README.md).
#
#   tools/unit_tests.sh                 build and run every test
#   tools/unit_tests.sh --coverage      ... with llvm-cov line/function coverage of the kernel sources
#   tools/unit_tests.sh -- ARGS         pass ARGS to the test binary (e.g. --gtest_filter='Pool.*')
#   OXOS_KERNEL_OPT=-O2 tools/unit_tests.sh   the kernel sources at the console build's optimisation (own build dir)
#   OXOS_STRESS_SECONDS=N               length of each Stress.* test (default 5)
#   LLVM=DIR tools/unit_tests.sh       clang from DIR (default as for the kernel build: /opt/llvm-21.1.8/bin, else /usr/lib/llvm-21/bin); LLVM= for the PATH's
#
# The tests are a 32-bit (i386) build with plain make (tests/unit/Makefile). Without a local multilib toolchain (g++-multilib, googletest sources in
# /usr/src/googletest) the script builds and runs them in a Docker image (tests/unit/Dockerfile).
set -eu
# LLVM=DIR takes clang and the coverage tools from DIR, else from the PATH.
if [ -z "${LLVM+set}" ]; then
    for candidate in /opt/llvm-21.1.8/bin /usr/lib/llvm-21/bin; do
        if [ -d "$candidate" ]; then
            LLVM=$candidate
            break
        fi
    done
fi
LLVM_DIR=${LLVM:+${LLVM%/}/}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
COVERAGE=OFF
if [ "${1:-}" = "--coverage" ]; then COVERAGE=ON; shift; fi
if [ "${1:-}" = "--" ]; then shift; fi

inner() {
    BUILD=$ROOT/build/tests/unit$( [ "$COVERAGE" = ON ] && echo _cov || true )$( [ -n "${OXOS_KERNEL_OPT:-}" ] && echo "_opt$(echo "$OXOS_KERNEL_OPT" | tr -dc 'A-Za-z0-9')" || true )
    make -s -C "$ROOT/tests/unit" -j"$(nproc)" CC="${LLVM_DIR}clang" CXX="${LLVM_DIR}clang++" BUILD="$BUILD" \
        COVERAGE=$( [ "$COVERAGE" = ON ] && echo 1 || echo 0 ) KERNEL_OPT="${OXOS_KERNEL_OPT:-}"
    if [ "$COVERAGE" = ON ]; then
        rm -f "$BUILD"/*.profraw
        LLVM_PROFILE_FILE="$BUILD/run.profraw" "$BUILD/oxos_unit_tests" "$@" || status=$?
        "${LLVM_DIR}llvm-profdata" merge -o "$BUILD/run.profdata" "$BUILD/run.profraw"
        "${LLVM_DIR}llvm-cov" report "$BUILD/oxos_unit_tests" -instr-profile="$BUILD/run.profdata" \
            -ignore-filename-regex='googletest|tests/unit' | tee "$BUILD/coverage.txt"
        "${LLVM_DIR}llvm-cov" show "$BUILD/oxos_unit_tests" -instr-profile="$BUILD/run.profdata" -format=html \
            -ignore-filename-regex='googletest|tests/unit' -output-dir="$BUILD/coverage_html" >/dev/null
        echo "coverage: $BUILD/coverage.txt, $BUILD/coverage_html/index.html"
        exit ${status:-0}
    fi
    exec "$BUILD/oxos_unit_tests" "$@"
}

if [ "${OXOS_UNIT_INNER:-}" = 1 ] || { [ -d /usr/src/googletest ] && echo 'int main(){}' | clang++ -m32 -x c++ - -o /dev/null 2>/dev/null; }; then
    inner "$@"
fi
# The image is tagged with its Dockerfile's hash, so a changed Dockerfile builds a new one.
IMAGE=oxos-unit-tests:$(sha256sum "$ROOT/tests/unit/Dockerfile" | cut -c1-12)
docker image inspect "$IMAGE" >/dev/null 2>&1 || docker build -t "$IMAGE" "$ROOT/tests/unit"
exec docker run --rm -u "$(id -u):$(id -g)" -e OXOS_UNIT_INNER=1 -e OXOS_TEST_LOG="${OXOS_TEST_LOG:-}" -e OXOS_STRESS_SECONDS="${OXOS_STRESS_SECONDS:-}" -e OXOS_KERNEL_OPT="${OXOS_KERNEL_OPT:-}" \
    -v "$ROOT:$ROOT" -w "$ROOT" "$IMAGE" sh tools/unit_tests.sh \
    $( [ "$COVERAGE" = ON ] && echo --coverage || true ) -- "$@"
