#!/usr/bin/env python3
import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path


def parse_args():
    parser = argparse.ArgumentParser()
    parser.add_argument("--minicc", required=True)
    parser.add_argument("--minivm", required=True)
    parser.add_argument("--source-root", required=True)
    parser.add_argument("--output-root", required=True)
    return parser.parse_args()


def output_text(value):
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", errors="replace")
    return value


def run(command, **kwargs):
    result = subprocess.run(command, **kwargs)
    if result.returncode != 0:
        stderr = output_text(result.stderr)
        stdout = output_text(result.stdout)
        raise RuntimeError(
            f"命令失败（{result.returncode}）：{' '.join(map(str, command))}\n{stdout}{stderr}"
        )
    return result


class MceSuite:
    def __init__(self, args):
        self.minicc = Path(args.minicc).resolve()
        self.minivm = Path(args.minivm).resolve()
        self.root = Path(args.source_root).resolve()
        self.output = Path(args.output_root).resolve()
        self.checks = 0

    def check(self, condition, message):
        self.checks += 1
        if not condition:
            raise AssertionError(message)

    def relative(self, path):
        return path.relative_to(self.root).as_posix()

    def result(self, path):
        value = json.loads(path.read_text(encoding="utf-8"))
        self.check(value["status"] == "ok", f"{path.name} 执行失败: {value}")
        return value

    def execute(self):
        if self.output.exists():
            shutil.rmtree(self.output)
        self.output.mkdir(parents=True)
        stage1_dir = self.output / "stage1"
        run([
            str(self.minicc),
            "compile",
            str(self.root / "bootstrap/minic.mc"),
            "--out-dir",
            str(stage1_dir),
        ], cwd=self.root)
        stage1 = stage1_dir / "program.asm"
        compiler = self.output / "compiler.mce"
        run([str(self.minivm), "assemble", str(stage1), str(compiler)], cwd=self.root)
        self.check(compiler.read_bytes().startswith(b"MCE1"), "compiler.mce 文件头错误")

        examples = [
            ("01_basic.mc", [4, 5, 14, 1, 1]),
            ("02_logic.mc", [0, 11, 1]),
            ("03_while.mc", [0, 15, 0]),
        ]
        commands = []
        for name, _ in examples:
            assembly = self.output / f"{name}.asm"
            executable = self.output / f"{name}.mce"
            compile_result = self.output / f"{name}.compile.json"
            run_result = self.output / f"{name}.run.json"
            commands.append(
                f"./{self.relative(compiler)} --stdin {self.relative(self.root / 'examples' / name)} "
                f"--stdout {self.relative(assembly)} --output {self.relative(compile_result)}"
            )
            commands.append(f"assemble {self.relative(assembly)} {self.relative(executable)}")
            commands.append(f"./{self.relative(executable)} --output {self.relative(run_result)}")
        commands.append("exit")
        session = run(
            [str(self.minivm)],
            cwd=self.root,
            input="\n".join(commands) + "\n",
            text=True,
            capture_output=True,
            timeout=180,
        )
        self.check("minivm interactive shell" in session.stdout, "未进入交互模式")

        for name, expected in examples:
            assembly = self.output / f"{name}.asm"
            executable = self.output / f"{name}.mce"
            self.check(assembly.stat().st_size > 0, f"{name} 汇编为空")
            self.check(executable.read_bytes().startswith(b"MCE1"), f"{name} MCE 文件头错误")
            self.result(self.output / f"{name}.compile.json")
            interactive = self.result(self.output / f"{name}.run.json")
            values = [item["value"] for item in interactive["variables"]]
            self.check(values == expected, f"{name} 交互执行结果错误: {values}，预期 {expected}")

            batch_result_path = self.output / f"{name}.batch.json"
            run([
                str(self.minivm),
                str(executable),
                "--output",
                str(batch_result_path),
            ], cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            batch = self.result(batch_result_path)
            batch_values = [item["value"] for item in batch["variables"]]
            self.check(batch_values == expected, f"{name} 非交互执行结果错误: {batch_values}")
            self.check(batch["steps"] == interactive["steps"], f"{name} 两种模式步数不同")

            batch_executable = self.output / f"{name}.batch.mce"
            run([
                str(self.minivm),
                "assemble",
                str(assembly),
                str(batch_executable),
            ], cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.check(
                batch_executable.read_bytes() == executable.read_bytes(),
                f"{name} 两种装配路径输出不一致",
            )

        # --out-dir 组织化输出链路：MiniC 版编译器一次运行自动产出
        # <base>.asm、<base>.mce 与 <base>.result.json，且结果 JSON 不再进终端。
        for name, expected in examples:
            stem = Path(name).stem
            out_dir = self.output / "outdir" / stem
            completed = run(
                [
                    str(self.minivm),
                    str(compiler),
                    "--stdin",
                    str(self.root / "examples" / name),
                    "--out-dir",
                    str(out_dir),
                ],
                cwd=self.root,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            assembly = out_dir / f"{stem}.asm"
            executable = out_dir / f"{stem}.mce"
            result_path = out_dir / f"{stem}.result.json"
            self.check(
                assembly.is_file() and assembly.stat().st_size > 0,
                f"{name} --out-dir 未生成非空 .asm",
            )
            self.check(
                executable.is_file() and executable.read_bytes().startswith(b"MCE1"),
                f"{name} --out-dir 未生成合法 .mce",
            )
            self.check(result_path.is_file(), f"{name} --out-dir 未生成 .result.json")
            self.check(
                '"status"' not in completed.stdout,
                f"{name} --out-dir 结果 JSON 仍输出到终端",
            )
            self.check(
                assembly.read_bytes() == (self.output / f"{name}.asm").read_bytes(),
                f"{name} --out-dir 汇编与既有产物不一致",
            )
            self.check(
                executable.read_bytes() == (self.output / f"{name}.mce").read_bytes(),
                f"{name} --out-dir MCE 与既有装配产物不一致",
            )
            # 结果 JSON 状态正确（其变量是编译器自身的，不与示例程序混淆）。
            self.result(result_path)
            # 生成的 .mce 可直接运行且结果一致。
            rerun_path = self.output / f"{name}.outdir.run.json"
            run(
                [str(self.minivm), str(executable), "--output", str(rerun_path)],
                cwd=self.root,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            rerun_values = [item["value"] for item in self.result(rerun_path)["variables"]]
            self.check(
                rerun_values == expected,
                f"{name} --out-dir 生成的 .mce 直接运行结果错误: {rerun_values}",
            )

        asm_result = self.output / "01_basic.asm.run.json"
        script = (
            f"run {self.relative(self.output / '01_basic.mc.asm')} "
            f"--output {self.relative(asm_result)}\nexit\n"
        )
        run([str(self.minivm)], cwd=self.root, input=script, text=True, capture_output=True)
        asm_values = [item["value"] for item in self.result(asm_result)["variables"]]
        self.check(asm_values == examples[0][1], "交互 run 文本汇编结果错误")


def main():
    suite = MceSuite(parse_args())
    try:
        suite.execute()
    except Exception as error:
        print(f"MCE 验证失败: {error}", file=sys.stderr)
        return 1
    print(f"MCE 验证通过：交互与非交互执行一致，共 {suite.checks} 项检查")
    return 0


if __name__ == "__main__":
    sys.exit(main())
