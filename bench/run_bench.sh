#!/usr/bin/env bash
#
# Build the Release preset and run the full benchmark suite, then print a single
# self-contained summary block (machine + compiler + flags alongside the numbers)
# ready to paste into the README.
#
# Three measurements, in order:
#   1. THROUGHPUT  — steady_clock-timed end-to-end feed replay (lob_throughput)
#   2. LATENCY     — per-submit distribution, passive vs aggressive (lob_latency)
#   3. MICRO       — Google Benchmark hot-op micro-benchmarks (lob_bench)
#
# Overridable via environment:
#   EVENTS_THROUGHPUT (default 1000000), EVENTS_LATENCY (default 500000),
#   SEED (default 1), REPS (throughput timed runs, default 7),
#   MICRO_MIN_TIME (per micro-bench, default 0.5s).
#
# Usage:  bench/run_bench.sh
set -euo pipefail

# Resolve repo root from this script's location, so it runs from anywhere.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${REPO_ROOT}"

EVENTS_THROUGHPUT="${EVENTS_THROUGHPUT:-1000000}"
EVENTS_LATENCY="${EVENTS_LATENCY:-500000}"
SEED="${SEED:-1}"
REPS="${REPS:-7}"
MICRO_MIN_TIME="${MICRO_MIN_TIME:-0.5s}"

BUILD_DIR="build/release"
BIN_DIR="${BUILD_DIR}/bin"

# ---------------------------------------------------------------------------
# 1. Build the optimized binaries. Progress goes to stderr so stdout stays the
#    clean, pasteable report.
# ---------------------------------------------------------------------------
echo ">> Configuring + building Release preset..." >&2
cmake --preset release >&2
cmake --build --preset release \
    --target lob_throughput lob_latency lob_bench >&2
echo >&2

# ---------------------------------------------------------------------------
# 2. Gather machine / toolchain provenance (best-effort, cross-platform).
# ---------------------------------------------------------------------------
OS_NAME="$(uname -s)"
OS_REL="$(uname -r)"
ARCH="$(uname -m)"

if [[ "${OS_NAME}" == "Darwin" ]]; then
    CPU_BRAND="$(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo unknown)"
    NCORES="$(sysctl -n hw.ncpu 2>/dev/null || echo '?')"
    MEM_BYTES="$(sysctl -n hw.memsize 2>/dev/null || echo 0)"
    MEM_GB="$(( MEM_BYTES / 1024 / 1024 / 1024 ))"
else
    CPU_BRAND="$(awk -F': ' '/model name/{print $2; exit}' /proc/cpuinfo 2>/dev/null || echo unknown)"
    NCORES="$(nproc 2>/dev/null || echo '?')"
    MEM_KB="$(awk '/MemTotal/{print $2; exit}' /proc/meminfo 2>/dev/null || echo 0)"
    MEM_GB="$(( MEM_KB / 1024 / 1024 ))"
fi

# Pull the exact compiler and Release flags out of the CMake cache, so the
# reported recipe is what actually built these binaries.
CACHE="${BUILD_DIR}/CMakeCache.txt"
# Strip everything up to the first '=' (values like -march=native contain '=').
CXX_PATH="$(awk '/^CMAKE_CXX_COMPILER:/{sub(/^[^=]*=/,""); print; exit}' "${CACHE}" 2>/dev/null || echo c++)"
CXX_FLAGS="$(awk '/^CMAKE_CXX_FLAGS_RELEASE:/{sub(/^[^=]*=/,""); print; exit}' "${CACHE}" 2>/dev/null || echo '')"
CXX_VERSION="$("${CXX_PATH}" --version 2>/dev/null | head -1 || echo unknown)"
GIT_COMMIT="$(git rev-parse --short HEAD 2>/dev/null || echo 'n/a')"

# ---------------------------------------------------------------------------
# 3. Run everything, capturing each tool's stdout.
# ---------------------------------------------------------------------------
echo ">> Running throughput..." >&2
THROUGHPUT_OUT="$("${BIN_DIR}/lob_throughput" "${EVENTS_THROUGHPUT}" "${SEED}" "${REPS}")"

echo ">> Running latency..." >&2
LATENCY_OUT="$("${BIN_DIR}/lob_latency" "${EVENTS_LATENCY}" "${SEED}")"

echo ">> Running micro-benchmarks..." >&2
MICRO_OUT="$("${BIN_DIR}/lob_bench" \
    --benchmark_filter='BM_SubmitResting|BM_SubmitCrossingDeep|BM_CancelResting' \
    --benchmark_min_time="${MICRO_MIN_TIME}" 2>/dev/null \
    | grep -E 'Benchmark|^BM_|^-----')"
echo >&2

# ---------------------------------------------------------------------------
# 4. Emit the pasteable summary block on stdout.
# ---------------------------------------------------------------------------
cat <<EOF
================================================================
 Limit Order Book — benchmark summary  ($(date -u '+%Y-%m-%d %H:%M UTC'))
================================================================
 Machine : ${CPU_BRAND} (${ARCH}, ${NCORES} cores, ${MEM_GB} GB)
 OS      : ${OS_NAME} ${OS_REL}
 Compiler: ${CXX_VERSION}
 Flags   : ${CXX_FLAGS}
 Commit  : ${GIT_COMMIT}
================================================================

${THROUGHPUT_OUT}

${LATENCY_OUT}

---- Micro-benchmarks (Google Benchmark, isolated hot ops) -----
${MICRO_OUT}
================================================================
EOF
