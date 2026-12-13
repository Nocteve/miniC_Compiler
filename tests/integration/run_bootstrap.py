#!/usr/bin/env python3
import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

MEMORY_WORDS = "16777216"
MAX_STEPS = "1000000000"


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--minicc", required=True)
    parser.add_argument("--minivm", required=True)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--output-root", required=True)
    return parser.parse_args()


def run(command, **kwargs):
    result = subprocess.run(command, **kwargs)
    if result.returncode != 0:
        stderr = result.stderr.decode("utf-8", errors="replace") if result.stderr else ""
        raise RuntimeError(f"命令失败（{result.returncode}）：{' '.join(map(str, command))}\n{stderr}")
    return result


class BootstrapSuite:
    def __init__(self, args):
        self.minicc = Path(args.minicc).resolve()
        self.minivm = Path(args.minivm).resolve()
        self.root = Path(args.source_root).resolve()
        self.output = Path(args.output_root).resolve()
        self.source = self.root / "bootstrap/minic.mc"
        self.checks = 0

    def check(self, condition, message):
        self.checks += 1
        if not condition:
            raise AssertionError(message)

    def compile_with_c(self):
        out = self.output / "stage1"
        out.mkdir(parents=True, exist_ok=True)
        run([str(self.minicc), "compile", str(self.source), "--out-dir", str(out)], cwd=self.root)
        assembly = out / "program.asm"
        self.check(assembly.is_file() and assembly.stat().st_size > 0, "C 版编译器未生成 stage1 汇编")
        return assembly

    def compile_with_vm(self, compiler, source, output_name):
        output = self.output / output_name
        result_path = self.output / f"{output_name}.result.json"
        with source.open("rb") as stdin, output.open("wb") as stdout:
            run([
                str(self.minivm),
                str(compiler),
                "--output",
                str(result_path),
                "--memory-words",
                MEMORY_WORDS,
                "--max-steps",
                MAX_STEPS,
            ], cwd=self.root, stdin=stdin, stdout=stdout, stderr=subprocess.PIPE)
        self.check(output.stat().st_size > 0, f"{output_name} 为空")
        self.check(output.read_bytes().startswith(b".target cminus-reg-v1"), f"{output_name} 缺少目标机标识")
        result = json.loads(result_path.read_text(encoding="utf-8"))
        self.check(result["status"] == "ok", f"编译器执行状态错误: {result}")
        return output

    def execute(self, assembly, output_name, expected):
        result_path = self.output / f"{output_name}.json"
        run([
            str(self.minivm),
            str(assembly),
            "--output",
            str(result_path),
            "--memory-words",
            MEMORY_WORDS,
            "--max-steps",
            MAX_STEPS,
        ], cwd=self.root, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        result = json.loads(result_path.read_text(encoding="utf-8"))
        self.check(result["status"] == "ok", f"{output_name} 执行失败: {result}")
        values = [item["value"] for item in result["variables"]]
        self.check(values == expected, f"{output_name} 变量结果错误: {values}，预期 {expected}")

    def execute_suite(self):
        if self.output.exists():
            shutil.rmtree(self.output)
        self.output.mkdir(parents=True)
        stage1 = self.compile_with_c()
        stage2 = self.compile_with_vm(stage1, self.source, "stage2.asm")
        stage3 = self.compile_with_vm(stage2, self.source, "stage3.asm")
        self.check(stage2.read_bytes() == stage3.read_bytes(), "stage2 与 stage3 汇编不一致")

        # 自举编译器只向 stdout 输出汇编，无法附带 program.map.json；
        # 按 VM 规格（§3.2），无映射时全部 .int 变量按内部名、int 值报告，
        # 顺序与声明一致（含内层作用域变量，布尔量以 0/1 表示）。
        examples = [
            ("01_basic.mc", [4, 5, 14, 1, 1]),
            ("02_logic.mc", [0, 11, 1]),
            ("03_while.mc", [0, 15, 0]),
        ]
        for name, expected in examples:
            source = self.root / "examples" / name
            assembly = self.compile_with_vm(stage2, source, f"{name}.asm")
            self.execute(assembly, f"{name}.result", expected)


def main():
    suite = BootstrapSuite(parse_args())
    try:
        suite.execute_suite()
    except Exception as error:
        print(f"bootstrap 验证失败: {error}", file=sys.stderr)
        return 1
    print(f"bootstrap 验证通过：stage2 == stage3，三个示例结果正确，共 {suite.checks} 项检查")
    return 0


if __name__ == "__main__":
    sys.exit(main())
