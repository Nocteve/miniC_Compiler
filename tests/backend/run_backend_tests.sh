#!/usr/bin/env bash
# MiniC 后端与虚拟机测试。
#
# 覆盖：
#   1. C 寄存器后端单元测试（对接真实头文件编译 codegen_reg.c，
#      仅 shim diag_report）；
#   2. 生成器输出的 golden 比对（.asm 与 .map.json）；
#   3. C 生成器输出 → Rust 虚拟机端到端执行；
#   4. 手写目标程序的端到端 golden 测试（带映射/不带映射、运行时错误、
#      加载错误、执行步数限制、执行轨迹）。
#
# 用法：bash tests/backend/run_backend_tests.sh [--release]
# 退出状态：0 全部通过；1 存在失败。

set -u
cd "$(dirname "$0")"
ROOT=../..
VM_DIR="$ROOT/vm"
BUILD=build
if [ -z "${CC:-}" ]; then
    if command -v cc >/dev/null 2>&1; then
        CC=cc
    elif command -v gcc >/dev/null 2>&1; then
        CC=gcc
    else
        CC=clang
    fi
fi
EXE_SUFFIX=""
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) EXE_SUFFIX=".exe" ;;
esac
MINIVM="$VM_DIR/target/debug/minivm$EXE_SUFFIX"
if [ "${1:-}" = "--release" ]; then
    MINIVM="$VM_DIR/target/release/minivm$EXE_SUFFIX"
fi

pass=0
fail=0
mkdir -p "$BUILD"

report() {
    if [ "$1" -eq 0 ]; then
        pass=$((pass + 1))
        echo "PASS: $2"
    else
        fail=$((fail + 1))
        echo "FAIL: $2"
    fi
}

# ---- 1. C 寄存器后端单元测试 ----
"$CC" -std=c17 -Wall -Wextra -Werror \
    -I "$ROOT/compiler/include" \
    test_codegen.c "$ROOT/compiler/src/codegen_reg.c" \
    -o "$BUILD/test_codegen$EXE_SUFFIX"
report $? "build C codegen test harness"

"./$BUILD/test_codegen$EXE_SUFFIX" "$BUILD"
report $? "C codegen unit tests (real headers)"

# ---- 2. 生成器输出 golden 比对 ----
diff -u expected/program1.asm "$BUILD/program1.asm"
report $? "program1.asm matches golden"
diff -u expected/program1.map.json "$BUILD/program1.map.json"
report $? "program1.map.json matches golden"
diff -u expected/program2.asm "$BUILD/program2.asm"
report $? "program2.asm matches golden"
diff -u expected/program2.map.json "$BUILD/program2.map.json"
report $? "program2.map.json matches golden"
diff -u expected/program3.asm "$BUILD/program3.asm"
report $? "program3.asm matches golden"
diff -u expected/program3.map.json "$BUILD/program3.map.json"
report $? "program3.map.json matches golden"

# ---- 3. 构建 Rust 虚拟机 ----
cargo build --manifest-path "$VM_DIR/Cargo.toml" -q
report $? "cargo build minivm/minic"

# ---- 4a. C 生成器输出 → VM 端到端 ----
"./$MINIVM" "$BUILD/program1.asm" --output "$BUILD/program1.result.json" 2>/dev/null
rc=$?
[ $rc -eq 0 ] && [ "$(jq -r '.status' "$BUILD/program1.result.json")" = "ok" ] \
    && [ "$(jq -r '.variables[0].value' "$BUILD/program1.result.json")" = "12" ]
report $? "codegen output executes end-to-end (v1 = 10 + 2 = 12)"

# ---- 4b. 手写目标程序 golden 测试 ----
run_case() {
    local name="$1" expected_exit="$2"; shift 2
    "./$MINIVM" "asm/$name.asm" --output "$BUILD/$name.result.json" "$@" 2>/dev/null
    local rc=$?
    if [ "$name" = "arith" ]; then
        : # map passed via extra args
    fi
    if [ $rc -ne "$expected_exit" ]; then
        report 1 "$name (exit $rc, want $expected_exit)"
        return
    fi
    diff -u "expected/$name.result.json" "$BUILD/$name.result.json"
    report $? "$name (exit $expected_exit)"
}

run_case arith 0 --map asm/arith.map.json
run_case branch 0
run_case loop 0
run_case bool 0 --map asm/bool.map.json
run_case divz 1
run_case overflow 1
run_case unexecuted_div 0
run_case badjump 2
run_case uninit 2

"./$MINIVM" asm/limit.asm --max-steps 100 --output "$BUILD/limit.result.json" 2>/dev/null
rc=$?
[ $rc -eq 3 ] && diff -u expected/limit.result.json "$BUILD/limit.result.json"
report $? "limit (exit 3, --max-steps 100)"

# ---- 4c. 执行轨迹 ----
"./$MINIVM" asm/arith.asm --trace "$BUILD/arith.trace.jsonl" --output /dev/null 2>/dev/null
rc=$?
lines=$(wc -l < "$BUILD/arith.trace.jsonl")
first=$(head -1 "$BUILD/arith.trace.jsonl" | jq -r '[.step,.opcode,.register,.value] | join(",")')
last=$(tail -1 "$BUILD/arith.trace.jsonl" | jq -r '.opcode')
[ $rc -eq 0 ] && [ "$lines" -eq 9 ] && [ "$first" = "1,movn,r1,3" ] && [ "$last" = "halt" ]
report $? "execution trace JSONL (9 steps, first movn r1=3, last halt)"

echo
echo "backend tests: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
