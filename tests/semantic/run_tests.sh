#!/usr/bin/env bash
# 语义与公共基础设施单元测试的直接构建运行脚本（不依赖根 CMake）。
# 用法: bash tests/semantic/run_tests.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BUILD_DIR="$ROOT/build/tests-semantic"
mkdir -p "$BUILD_DIR"

gcc -std=c17 -Wall -Wextra -Wpedantic -g \
    -I "$ROOT/compiler/include" \
    "$ROOT/compiler/src/common.c" \
    "$ROOT/compiler/src/diagnostic.c" \
    "$ROOT/compiler/src/json.c" \
    "$ROOT/compiler/src/symbol.c" \
    "$ROOT/compiler/src/semantic.c" \
    "$ROOT/tests/semantic/test_main.c" \
    "$ROOT/tests/semantic/test_common.c" \
    "$ROOT/tests/semantic/test_diagnostic.c" \
    "$ROOT/tests/semantic/test_json.c" \
    "$ROOT/tests/semantic/test_symbol.c" \
    "$ROOT/tests/semantic/test_semantic.c" \
    -o "$BUILD_DIR/semantic_tests"

"$BUILD_DIR/semantic_tests"
