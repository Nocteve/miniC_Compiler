#!/usr/bin/env python3
import argparse
import json
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ARTIFACTS = [
    "tokens.json",
    "ast.json",
    "ast.svg",
    "checked_ast.json",
    "symbols.json",
    "program.tac",
    "program.cfg.json",
    "program.cfg.svg",
    "program.opt.tac",
    "program.opt.cfg.json",
    "program.opt.cfg.svg",
    "program.opt.json",
    "program.asm",
    "program.map.json",
    "program.result.json",
    "program.trace.jsonl",
    "report.html",
]


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--minic", required=True)
    parser.add_argument("--minicc", required=True)
    parser.add_argument("--minivm", required=True)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--output-root", required=True)
    return parser.parse_args()


class IntegrationSuite:
    def __init__(self, args):
        self.minic = Path(args.minic).resolve()
        self.minicc = Path(args.minicc).resolve()
        self.minivm = Path(args.minivm).resolve()
        self.root = Path(args.source_root).resolve()
        self.output = Path(args.output_root).resolve()
        self.checks = 0

    def check(self, condition, message):
        self.checks += 1
        if not condition:
            raise AssertionError(message)

    def run(self, source, output_name, expected_code=0, no_opt=False, stdin_text=None):
        out = self.output / output_name
        if out.exists():
            shutil.rmtree(out)
        out.mkdir(parents=True)
        command = [
            str(self.minic),
            "run",
            str(source),
            "--out-dir",
            str(out),
            "--minicc",
            str(self.minicc),
            "--minivm",
            str(self.minivm),
        ]
        if no_opt:
            command.append("--no-opt")
        result = subprocess.run(command, cwd=self.root, input=stdin_text, capture_output=True, text=True, encoding="utf-8")
        self.check(
            result.returncode == expected_code,
            f"{source.name} 退出码 {result.returncode}，预期 {expected_code}\n{result.stdout}\n{result.stderr}",
        )
        return out, result

    def result(self, out):
        return json.loads((out / "program.result.json").read_text(encoding="utf-8"))

    def variables(self, out):
        return {item["name"]: item["value"] for item in self.result(out)["variables"]}

    def check_artifacts(self, out):
        for name in ARTIFACTS:
            path = out / name
            self.check(path.is_file(), f"缺少结果文件 {path}")
            self.check(path.stat().st_size > 0, f"结果文件为空 {path}")
        for path in out.glob("*.json"):
            json.loads(path.read_text(encoding="utf-8"))
        for path in out.glob("*.svg"):
            root = ET.parse(path).getroot()
            self.check(root.tag.endswith("svg"), f"SVG 根节点错误 {path}")
        html = (out / "report.html").read_text(encoding="utf-8")
        for section in ["源程序", "Token 流", "AST", "符号表", "原始 TAC", "优化后 TAC", "目标代码", "执行结果", "AST 图", "原始 CFG", "优化后 CFG"]:
            self.check(section in html, f"HTML 缺少 {section}")
        for feature in ["最终变量", "执行步数", "优化统计", "展开全部", "收起全部", "@media", "<nav", "<table"]:
            self.check(feature in html, f"HTML 缺少演示功能: {feature}")
        self.check(html.count("<details") >= 5, "HTML 长篇阶段输出未充分折叠")
        self.check("查看 Token 流 JSON（1 行）" not in html, "HTML 格式化 JSON 的行数统计错误")
        self.check('src="ast.svg"' in html, "HTML 未引用本地 AST SVG")
        self.check('src="program.cfg.svg"' in html, "HTML 未引用本地原始 CFG SVG")
        self.check('src="program.opt.cfg.svg"' in html, "HTML 未引用本地优化 CFG SVG")
        self.check('src="http' not in html and 'href="http' not in html, "HTML 依赖外部资源")

    def valid_program(self, source, output_name, expected):
        optimized, _ = self.run(source, output_name)
        original, _ = self.run(source, output_name + "-noopt", no_opt=True)
        self.check_artifacts(optimized)
        self.check(self.variables(optimized) == expected, f"{source.name} 变量结果错误: {self.variables(optimized)}")
        opt_result = self.result(optimized)
        raw_result = self.result(original)
        self.check(opt_result["status"] == "ok", f"{source.name} 未正常终止")
        for key in ["status", "exit_code", "variables", "error"]:
            self.check(opt_result[key] == raw_result[key], f"{source.name} 优化前后 {key} 不一致")
        return optimized

    def io_memory(self):
        source = self.root / "tests/integration/cases/io_memory.mc"
        optimized, opt_process = self.run(source, "io-memory", stdin_text="ABC")
        original, raw_process = self.run(source, "io-memory-noopt", no_opt=True, stdin_text="ABC")
        self.check_artifacts(optimized)
        expected = {
            "first": 65,
            "second": 66,
            "third": 67,
            "restored": 65,
            "next": 67,
            "empty": 0,
            "eof": -1,
        }
        self.check(self.variables(optimized) == expected, f"字节 I/O 与内存变量结果错误: {self.variables(optimized)}")
        self.check(self.variables(original) == expected, "未优化路径的字节 I/O 与内存结果不一致")
        for process in [opt_process, raw_process]:
            self.check(process.stdout.startswith("ACC132\ntrue\n"), f"目标程序标准输出错误: {process.stdout!r}")
        opt_target_output = opt_process.stdout.split("minic: report written", 1)[0]
        raw_target_output = raw_process.stdout.split("minic: report written", 1)[0]
        self.check(opt_target_output == raw_target_output, "优化前后目标程序输入输出顺序不一致")

    def compile_error(self, filename, stage):
        source = self.root / "tests/integration/cases" / filename
        out, _ = self.run(source, stage + "-error", expected_code=1)
        errors = json.loads((out / "errors.json").read_text(encoding="utf-8"))
        self.check(errors["status"] == "failed", f"{filename} errors.json 状态错误")
        self.check(len(errors["errors"]) > 0, f"{filename} 没有诊断")
        self.check(all(item["stage"] == stage for item in errors["errors"]), f"{filename} 错误阶段错误")
        self.check(all(item["span"]["line"] >= 1 and item["span"]["column"] >= 1 for item in errors["errors"]), f"{filename} 错误位置无效")
        self.check(not (out / "program.asm").exists(), f"{filename} 错误后仍生成目标代码")
        if stage == "semantic":
            symbols = json.loads((out / "symbols.json").read_text(encoding="utf-8"))
            self.check("symbols" in symbols and "scopes" in symbols, f"{filename} 语义错误时未输出符号表")
        report = out / "report.html"
        self.check(report.is_file(), f"{filename} 缺少编译错误展示页")
        html = report.read_text(encoding="utf-8")
        self.check("编译失败" in html, f"{filename} 错误展示页未显示编译失败状态")

    def runtime_error(self, filename, kind, line):
        source = self.root / "tests/integration/cases" / filename
        out, process = self.run(source, kind, expected_code=1)
        result = self.result(out)
        self.check(result["status"] == "runtime-error", f"{filename} 状态错误")
        self.check(result["error"]["kind"] == kind, f"{filename} 错误类别错误")
        self.check(result["error"]["location"]["line"] == line, f"{filename} 源码行号错误")
        self.check(filename in result["error"]["location"]["file"], f"{filename} 未映射到源文件")
        self.check(f":{line}:" in process.stderr, f"{filename} 终端未显示源码行号: {process.stderr}")
        report = out / "report.html"
        self.check(report.is_file(), f"{filename} 缺少运行时错误展示页")
        html = report.read_text(encoding="utf-8")
        for marker in ["执行结果", kind, filename, str(line)]:
            self.check(marker in html, f"{filename} 错误展示页缺少 {marker}")

    def execute(self):
        examples = self.root / "examples"
        cases = self.root / "tests/integration/cases"
        self.valid_program(examples / "01_basic.mc", "01-basic", {"a": 4, "b": 5, "c": 14, "same": True})
        self.valid_program(examples / "02_logic.mc", "02-logic", {"a": 0, "b": 11, "flag": True})
        self.valid_program(examples / "03_while.mc", "03-while", {"n": 0, "sum": 15, "running": False})
        self.valid_program(cases / "loop.mc", "loop", {"i": 5, "sum": 10})
        self.valid_program(cases / "scope.mc", "scope", {"a": 11})
        self.valid_program(
            cases / "bool_equality.mc",
            "bool-equality",
            {"a": True, "b": False, "eq": False, "ne": True, "flipped": True, "x": 4, "rel": True},
        )
        self.io_memory()

        optimized = self.valid_program(cases / "optimization.mc", "optimization", {"a": 15, "condition": True, "preserved": 99})
        statistics = json.loads((optimized / "program.opt.json").read_text(encoding="utf-8"))
        self.check(statistics["constant_folds"] >= 1, "常量折叠未生效")
        self.check(statistics["constant_propagations"] >= 1, "常量传播未生效")
        self.check(statistics["branches_simplified"] >= 1, "分支化简未生效")
        self.check(statistics["unreachable_blocks_removed"] >= 1, "不可达块消除未生效")
        self.check(statistics["dead_temporary_instructions_removed"] >= 1, "死亡临时变量消除未生效")
        self.check(statistics["instructions_after"] < statistics["instructions_before"], "优化未减少指令")

        self.compile_error("lexical_error.mc", "lexer")
        self.compile_error("syntax_error.mc", "parser")
        self.compile_error("type_error.mc", "semantic")
        self.compile_error("undeclared_error.mc", "semantic")
        self.runtime_error("division_zero.mc", "divide-by-zero", 5)
        self.runtime_error("overflow.mc", "overflow", 4)
        self.runtime_error("byte_range.mc", "byte-out-of-range", 3)
        self.runtime_error("negative_address.mc", "negative-address", 3)
        self.runtime_error("address_oob.mc", "address-out-of-bounds", 3)

        first, _ = self.run(examples / "01_basic.mc", "deterministic-a")
        second, _ = self.run(examples / "01_basic.mc", "deterministic-b")
        for name in ["tokens.json", "ast.json", "symbols.json", "program.tac", "program.opt.tac", "program.asm"]:
            self.check((first / name).read_bytes() == (second / name).read_bytes(), f"重复编译输出不确定: {name}")


def main():
    suite = IntegrationSuite(parse_args())
    try:
        suite.execute()
    except Exception as error:
        print(f"集成测试失败: {error}", file=sys.stderr)
        return 1
    print(f"集成测试全部通过，共 {suite.checks} 项检查")
    return 0


if __name__ == "__main__":
    sys.exit(main())
