# MiniC 简化编译器

本项目实现《编译原理课程设计》要求的完整编译流水线，采用 C17 编写编译器主体、Rust 编写寄存器虚拟机和统一运行驱动。

```text
MiniC 源程序
→ Token 序列
→ AST
→ 语义检查与符号表
→ 三地址码 TAC
→ CFG 与优化
→ 寄存器目标代码
→ Rust 虚拟机执行结果
```

## 功能

- `int`、`bool`、变量声明、初始化、默认初始化和赋值；
- 算术、关系、相等和逻辑表达式；
- `if`、`if-else`、`while` 和嵌套作用域；
- 严格类型检查、未声明及重复声明检查；
- `&&`、`||` 短路求值；
- `read_byte/write_byte` 控制台字节 I/O，`printi/printb` 调试输出；
- `load/store` 整数地址访存和可配置线性内存；
- 七类基础 TAC、基本块和控制流图；
- 常量折叠、跨基本块常量传播、分支化简、不可达代码和死亡临时变量消除；
- 基于课件 `C--Reg` 的寄存器目标代码；
- `bootstrap/minic.mc`：使用 MiniC 实现的编译器，支持虚拟机内多阶段编译；
- Rust 虚拟机、32 位整数溢出和除零检查、执行轨迹及步数保护；
- AST/CFG 的 SVG 图，以及带流水线导航、统计摘要、变量表格、折叠代码区和优化对比的离线 `report.html`；
- 词法、语法、语义、目标代码和运行时错误诊断。

## 环境要求

- 支持 C17 的 GCC 或兼容编译器；
- CMake 3.20 及以上；
- Rust stable 与 Cargo；
- 运行端到端测试需要 Python 3；
- 后端 shell 测试需要 Bash、`jq` 和常用 Unix 工具，Windows 可使用 Git Bash；
- 后端测试自动检测 `cc`、GCC 或 Clang，也可通过环境变量 `CC` 指定编译器。

可视化直接生成 SVG/HTML，不需要 Graphviz。

## 构建

Windows + MinGW：

```bash
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build -j4
```

生成程序：

```text
build/bin/minicc.exe
build/bin/minivm.exe
build/bin/minic.exe
```

Linux 和 macOS 使用对应平台的默认 CMake 生成器：

```bash
cmake -S . -B build
cmake --build build -j4
```

可执行文件统一位于 `build/bin/`。C 与 Rust 源码均按源码级跨平台设计，需要在每个操作系统上分别构建；同一份 `.asm`、`.mce` 和 `.map.json` 可交给对应平台的虚拟机执行。

当前已在 Windows 上完成完整验证；在 WSL2 Ubuntu 中使用原生 Linux GCC 以严格 C17 和 `-Werror` 构建全部 C 编译器源码、运行三个正式示例及语义错误用例，并确认生成的目标汇编与 Windows 一致。Rust 虚拟机的 Linux 构建以及 macOS 构建仍需在具备相应工具链的环境中实测。

## 完整编译与执行

```bash
./build/bin/minic.exe run examples/01_basic.mc --out-dir results/01_basic
./build/bin/minic.exe run examples/02_logic.mc --out-dir results/02_logic
./build/bin/minic.exe run examples/03_while.mc --out-dir results/03_while
```

`minic` 自动调用同目录下的 `minicc` 和 `minivm`。也可以通过 `--minicc`、`--minivm` 指定路径。

使用未优化 TAC 生成目标代码：

```bash
./build/bin/minic.exe run examples/01_basic.mc \
  --out-dir results/01_basic_noopt --no-opt
```

打开结果目录中的 `report.html`，可以查看源程序、各阶段数据、目标代码、执行结果以及 AST/CFG 图。

## 分阶段运行

```bash
./build/bin/minicc.exe lex examples/01_basic.mc --out-dir results/lex
./build/bin/minicc.exe parse examples/01_basic.mc --out-dir results/parse
./build/bin/minicc.exe check examples/01_basic.mc --out-dir results/check
./build/bin/minicc.exe ir examples/01_basic.mc --out-dir results/ir
./build/bin/minicc.exe compile examples/01_basic.mc --out-dir results/compile
```

直接执行目标代码：

```bash
./build/bin/minivm.exe results/compile/program.asm \
  --map results/compile/program.map.json \
  --output results/compile/program.result.json \
  --trace results/compile/program.trace.jsonl
```

常用虚拟机参数：

- `--max-steps N`：修改最大执行步数，默认 1,000,000,000；
- `--memory-words N`：修改线性 `int32` 内存容量，默认 16,777,216 个单元（64 MiB）；
- `--stdin FILE`、`--stdout FILE`：分别连接程序的标准输入和标准输出；
- `--all-variables`：输出非 `main` 最外层作用域变量；
- `--output FILE`：保存结果 JSON；
- `--out-dir DIR`：组织化输出目录——自动建目录并捕获程序 stdout，按内容命名（合法汇编 `<base>.asm` 并附带自动装配的 `<base>.mce`，合法 MCE `<base>.mce`，其余 `<base>.out`），结果 JSON 默认写 `<DIR>/<base>.result.json` 而不是终端；`base` 取 `--stdin FILE` 的文件 stem（否则取程序路径 stem），显式 `--stdout`/`--output` 优先；
- `--trace FILE`：保存 JSONL 执行轨迹。

## MCE 与交互式虚拟机

把文本汇编装配为虚拟机可执行文件，并直接运行：

```bash
./build/bin/minivm.exe assemble results/compile/program.asm results/compile/program.mce
./build/bin/minivm.exe results/compile/program.mce
```

不带目标文件启动时进入交互模式：

```bash
./build/bin/minivm.exe
```

常用命令：

```text
run results/compile/program.asm
./results/compile/program.mce
assemble results/compile/program.asm results/compile/program.mce
help
exit
```

在交互模式中运行 MiniC 版编译器，`--out-dir` 一步生成汇编、MCE 与结果 JSON：

```text
./build/bin/minivm.exe assemble build/bootstrap/stage1/program.asm build/bootstrap/compiler.mce
./build/bin/minivm.exe
minivm> ./build/bootstrap/compiler.mce --stdin examples/01_basic.mc --out-dir build/bootstrap/01_basic
minivm> ./build/bootstrap/01_basic/01_basic.mce
minivm> exit
```

第一条命令在 `build/bootstrap/01_basic/` 下生成 `01_basic.asm`（编译器输出的文本汇编）、自动装配的 `01_basic.mce` 和 `01_basic.result.json`；第二条直接执行生成的 MCE。

内存容量和最大步数在启动时指定，未指定则使用上述默认值。交互命令中的 `--stdout` 保存程序输出，`--output` 保存虚拟机结果 JSON，`--out-dir DIR` 按内容命名组织化输出三者。

## 字节 I/O 与地址内存

```c
int ch = read_byte();
while (ch >= 0) {
    store(ch, ch);
    write_byte(load(ch));
    ch = read_byte();
}
```

内存地址从 0 开始按 32 位字编号，默认初始化为 0，越界访问和非法输出字节会报告运行时错误。目标程序使用标准输出产生数据时，通过 `--output FILE` 将虚拟机结果 JSON 写到单独文件：

```bash
./build/bin/minivm.exe program.asm --output result.json < input.txt > output.txt
```

## 结果文件

每次完整执行生成：

| 文件 | 内容 |
|---|---|
| `tokens.json` | Token 序列及源位置 |
| `ast.json`、`checked_ast.json` | 原始及语义标注 AST |
| `symbols.json` | 符号表和作用域树 |
| `program.tac` | 原始三地址码 |
| `program.opt.tac` | 优化后三地址码 |
| `program.cfg.json/svg` | 原始控制流图 |
| `program.opt.cfg.json/svg` | 优化后控制流图 |
| `program.opt.json` | 优化统计 |
| `program.asm` | 寄存器目标汇编 |
| `program.mce` | 由 `assemble` 生成的虚拟机可执行文件 |
| `program.map.json` | TAC、目标代码、源位置及变量映射 |
| `program.result.json` | 执行状态、最终变量或错误 |
| `program.trace.jsonl` | 执行轨迹 |
| `ast.svg` | AST 图 |
| `report.html` | 完整流程展示页 |

错误程序保留错误发生前的阶段输出，并生成 `errors.json`。

## 测试

```bash
ctest --test-dir build --output-on-failure
cargo test --manifest-path vm/Cargo.toml
```

MiniC 版编译器的阶段产物与示例验证（共 23 项检查，包含 `stage2 == stage3`），以及 MCE 与交互式虚拟机验证（共 58 项检查）：

```bash
cmake --build build --target check_bootstrap
cmake --build build --target check_mce
```

MSVC 等多配置生成器需要增加 `--config Debug`。在其他平台直接运行测试脚本时，将可执行文件路径替换为 `build/bin/minicc` 和 `build/bin/minivm`。

测试包括：

- 前端 44 个测试、415 项检查；
- 公共基础设施和语义分析 2433 项检查；
- TAC、CFG、优化 340 项检查；
- Rust 虚拟机 116 个测试（库 101 个、CLI 15 个）；
- 后端 21 个测试，其中 C 代码生成包含 134 项断言；
- 端到端集成 662 项检查：三个正式示例、优化等价性、错误阶段、运行时源位置、结果文件、HTML/SVG 和重复编译确定性；
- MinGW 与 MSVC 的根 CTest 均为 7/7；`check_bootstrap` 执行 MiniC 版编译器 23 项检查，`check_mce` 执行 MCE 与交互式虚拟机 58 项检查。

## 正式示例结果

| 示例 | 最终变量 |
|---|---|
| `01_basic.mc` | `a=4, b=5, c=14, same=true` |
| `02_logic.mc` | `a=0, b=11, flag=true` |
| `03_while.mc` | `n=0, sum=15, running=false` |

## 文档

- [MiniC 语言规格](docs/MiniC语言规格说明书.md)
- [TAC、CFG 与优化规格](docs/TAC与优化规格说明书.md)
- [寄存器目标指令集与虚拟机规格](docs/寄存器目标指令集与虚拟机规格说明书.md)
- [系统架构与模块接口](docs/系统架构与模块接口设计.md)
- [测试与验收方案](docs/测试与验收方案.md)
- [总体设计与验收报告](reports/小组总体设计与验收报告.md)

## 项目结构

```text
compiler/       C17 编译器主体
vm/             Rust 虚拟机与统一驱动
bootstrap/      MiniC 编写的编译器
examples/       三个正式验收源程序
tests/          单元、后端及端到端测试
docs/           语言、IR、目标机、架构和验收设计
reports/        总体设计与验收报告
results/        运行后生成的阶段输出（不纳入版本控制）
```
