//! 交互式虚拟机 Shell 与统一程序运行器。
//!
//! 无程序参数启动 `minivm` 时进入交互模式（提示符 `minivm> `）：
//! - `run program.asm [选项]`：执行目标程序（`.mce` 亦可）；
//! - `./program.mce [选项]`（或任何 `.mce` 路径）：直接执行，无需 `run`；
//! - `assemble input.asm output.mce`：把文本汇编装配为 MCE；
//! - `help` / `exit`（或 `quit`）。
//!
//! run/./ 接受的选项：`--stdin FILE`/`--stdout FILE`（程序标准 I/O 连接文件）、
//! `--output FILE`（VM 结果 JSON，与 `--stdout` 严格区分）、`--out-dir DIR`
//! （组织化输出目录）、`--map FILE`、`--trace FILE`、`--all-variables`。
//! 资源参数（`--memory-words`/`--max-steps`）只在启动时接受，进入 Shell 后固定。
//!
//! `--out-dir DIR` 自动建目录并按内容识别程序 stdout：
//! 合法文本汇编写 `<base>.asm` 并额外装配出 `<base>.mce`；合法 MCE 写
//! `<base>.mce`；其余写 `<base>.out`。结果 JSON 默认写
//! `<DIR>/<base>.result.json`，不再输出到终端。`base` 取 `--stdin FILE` 的
//! 文件 stem，未给 `--stdin` 时取程序路径 stem。显式 `--stdout`/`--output`
//! 优先于 out-dir 默认值，可共存。
//!
//! 命令失败打印错误并回到提示符，不退出 Shell。Shell 自身的命令输入与程序
//! 输入共用终端时会因行缓冲预取产生冲突，需要控制台输入的程序应使用
//! `--stdin FILE` 提供输入。

use crate::assembly::{parse_assembly, Assembly, LoadError};
use crate::machine::{execute_io, ByteInput, ByteOutput, StdinByteInput, StdoutByteOutput};
use crate::mce::{decode_mce, encode_mce, MceError};
use crate::result::{build_result_json, parse_map, trace_jsonl};
use std::fs::File;
use std::io::{BufReader, BufWriter, Write};

/// 交互 Shell 提示符。
pub const PROMPT: &str = "minivm> ";

/// 目标程序加载失败（文本汇编或 MCE）。
#[derive(Debug, Clone)]
pub enum ProgramLoadError {
    Asm(LoadError),
    Mce(MceError),
    Io(String),
}

impl ProgramLoadError {
    /// 供结果 JSON 使用的行号（MCE/IO 错误无文本行号，记 0）。
    pub fn line(&self) -> usize {
        match self {
            ProgramLoadError::Asm(error) => error.line,
            _ => 0,
        }
    }

    pub fn message(&self) -> String {
        match self {
            ProgramLoadError::Asm(error) => error.message.clone(),
            ProgramLoadError::Mce(error) => error.message.clone(),
            ProgramLoadError::Io(message) => message.clone(),
        }
    }

    /// 转成可写入结果 JSON 的加载错误结构。
    pub fn as_load_error(&self) -> LoadError {
        LoadError {
            line: self.line(),
            message: self.message(),
        }
    }
}

impl std::fmt::Display for ProgramLoadError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProgramLoadError::Asm(error) => write!(f, "{error}"),
            ProgramLoadError::Mce(error) => write!(f, "{error}"),
            ProgramLoadError::Io(message) => write!(f, "{message}"),
        }
    }
}

/// 一次程序运行请求（选项集合在非交互与交互模式间共享）。
#[derive(Debug, Clone, Default)]
pub struct RunRequest {
    pub path: String,
    pub map: Option<String>,
    pub trace: Option<String>,
    /// VM 结果 JSON 的输出文件（None 表示打印到宿主输出）。
    pub output: Option<String>,
    /// 程序 stdin 来源文件（None 表示继承终端或空输入）。
    pub stdin: Option<String>,
    /// 程序 stdout 目标文件（None 表示写终端）。
    pub stdout: Option<String>,
    /// 组织化输出目录：捕获程序 stdout 并按内容命名，结果 JSON 默认写入其中。
    pub out_dir: Option<String>,
    pub all_variables: bool,
}

/// 统一程序运行器：负责加载（asm/mce）、执行、轨迹与结果写出。
/// 资源（内存容量、步数上限）在构造时固定。
pub struct Runner {
    pub memory_words: usize,
    pub max_steps: u64,
    /// 程序未指定 `--stdin`/`--stdout` 时是否继承真实终端标准 I/O。
    pub inherit_stdio: bool,
}

/// 一次程序运行的完整产物：执行结果与结果 JSON（错误定位可直接取用）。
pub struct RunOutcome {
    pub outcome: crate::machine::ExecOutcome,
    pub result_json: serde_json::Value,
}

impl Runner {
    /// 按扩展名加载目标程序：`.mce` 走 MCE 解码，其余按文本汇编解析。
    pub fn load_program(&self, path: &str) -> Result<Assembly, ProgramLoadError> {
        let bytes = std::fs::read(path)
            .map_err(|error| ProgramLoadError::Io(format!("cannot read '{path}': {error}")))?;
        if path.ends_with(".mce") {
            decode_mce(&bytes).map_err(ProgramLoadError::Mce)
        } else {
            let source = String::from_utf8(bytes).map_err(|_| {
                ProgramLoadError::Io(format!("'{path}' is not valid UTF-8 assembly"))
            })?;
            parse_assembly(&source).map_err(ProgramLoadError::Asm)
        }
    }

    /// 执行已加载的程序并写出轨迹与结果 JSON（`host` 接收结果文本与诊断）。
    pub fn execute_loaded(
        &self,
        assembly: &Assembly,
        request: &RunRequest,
        host: &mut dyn Write,
    ) -> Result<RunOutcome, String> {
        let map = request
            .map
            .as_deref()
            .map(|path| match std::fs::read_to_string(path) {
                Ok(text) => Some(text),
                Err(error) => {
                    let _ = writeln!(host, "minivm: warning: cannot read map '{path}': {error}");
                    None
                }
            })
            .and_then(|text| text.and_then(|text| parse_map(&text)));

        let mut program_input: Box<dyn ByteInput> = match &request.stdin {
            Some(path) => {
                Box::new(BufReader::new(File::open(path).map_err(|error| {
                    format!("cannot open program stdin '{path}': {error}")
                })?))
            }
            None if self.inherit_stdio => Box::new(StdinByteInput::new()),
            None => Box::new(std::io::Cursor::new(Vec::new())),
        };
        // out-dir 且未显式 --stdout 时捕获程序 stdout，执行后按内容分类写出。
        let capture_output = request.out_dir.is_some() && request.stdout.is_none();
        let mut captured: Vec<u8> = Vec::new();
        let mut program_output: Box<dyn ByteOutput + '_> = match &request.stdout {
            Some(path) => {
                Box::new(BufWriter::new(File::create(path).map_err(|error| {
                    format!("cannot open program stdout '{path}': {error}")
                })?))
            }
            None if capture_output => Box::new(captured.by_ref()),
            None => Box::new(StdoutByteOutput::new()),
        };

        let outcome = execute_io(
            assembly,
            &crate::machine::ExecOptions {
                max_steps: self.max_steps,
                collect_trace: request.trace.is_some(),
                memory_words: self.memory_words,
            },
            program_input.as_mut(),
            program_output.as_mut(),
        );
        drop(program_output); // 释放对 captured 的借用，便于随后按内容写出

        if let Some(trace_path) = request.trace.as_deref() {
            std::fs::write(trace_path, trace_jsonl(&outcome.trace))
                .map_err(|error| format!("cannot write '{trace_path}': {error}"))?;
        }

        if let Some(out_dir) = request.out_dir.as_deref() {
            std::fs::create_dir_all(out_dir)
                .map_err(|error| format!("cannot create out-dir '{out_dir}': {error}"))?;
            if capture_output {
                write_organized_output(out_dir, &out_base(request), &captured)
                    .map_err(|error| format!("cannot write into out-dir '{out_dir}': {error}"))?;
            }
        }

        let result = build_result_json(&outcome, map.as_ref(), request.all_variables);
        let text = serde_json::to_string_pretty(&result).expect("result JSON");
        match result_json_path(request) {
            Some(path) => {
                if let Some(parent) = path.parent() {
                    std::fs::create_dir_all(parent).map_err(|error| {
                        format!("cannot create '{}': {error}", parent.display())
                    })?;
                }
                std::fs::write(&path, text)
                    .map_err(|error| format!("cannot write '{}': {error}", path.display()))?;
            }
            None => {
                writeln!(host, "{text}").map_err(|error| error.to_string())?;
            }
        }
        Ok(RunOutcome {
            outcome,
            result_json: result,
        })
    }

    /// 加载并执行目标程序。
    pub fn execute(
        &self,
        request: &RunRequest,
        host: &mut dyn Write,
    ) -> Result<RunOutcome, String> {
        let assembly = self
            .load_program(&request.path)
            .map_err(|error| error.to_string())?;
        self.execute_loaded(&assembly, request, host)
    }
}

/// 装配文本汇编为 MCE 文件（复用文本加载器的全部校验）。
pub fn assemble_file(input: &str, output: &str) -> Result<Assembly, ProgramLoadError> {
    let source = std::fs::read_to_string(input)
        .map_err(|error| ProgramLoadError::Io(format!("cannot read '{input}': {error}")))?;
    let assembly = parse_assembly(&source).map_err(ProgramLoadError::Asm)?;
    let bytes = encode_mce(&assembly);
    std::fs::write(output, bytes)
        .map_err(|error| ProgramLoadError::Io(format!("cannot write '{output}': {error}")))?;
    Ok(assembly)
}

/// 组织化输出的文件 base：取 `--stdin FILE` 的文件 stem，未给 `--stdin` 时
/// 回退取运行程序路径的 stem，两者都取不到时用 `program`。
pub fn out_base(request: &RunRequest) -> String {
    let stem = |path: &str| {
        std::path::Path::new(path)
            .file_stem()
            .map(|stem| stem.to_string_lossy().into_owned())
            .filter(|stem| !stem.is_empty())
    };
    request
        .stdin
        .as_deref()
        .and_then(stem)
        .or_else(|| stem(&request.path))
        .unwrap_or_else(|| "program".to_string())
}

/// 程序 stdout 字节的内容类别（决定 out-dir 中的命名）。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum OutputKind {
    /// 合法 cminus-reg-v1 文本汇编。
    Assembly,
    /// 合法 MCE 字节序列。
    Mce,
    /// 其他输出（含解析失败的文本，按普通输出处理）。
    Raw,
}

/// 识别程序 stdout 内容：UTF-8 且文本汇编解析成功为 `Assembly`，
/// MCE 解码成功为 `Mce`，其余为 `Raw`。
pub fn classify_output(bytes: &[u8]) -> OutputKind {
    if let Ok(text) = std::str::from_utf8(bytes) {
        if parse_assembly(text).is_ok() {
            return OutputKind::Assembly;
        }
    }
    if decode_mce(bytes).is_ok() {
        return OutputKind::Mce;
    }
    OutputKind::Raw
}

/// 按内容识别把程序 stdout 写入 out-dir：文本汇编写 `<base>.asm` 并额外
/// 装配 `<base>.mce`；MCE 写 `<base>.mce`；其余写 `<base>.out`。
/// 返回实际写出的文件路径（`base` 不得含路径分隔符）。
pub fn write_organized_output(
    out_dir: &str,
    base: &str,
    bytes: &[u8],
) -> Result<Vec<std::path::PathBuf>, String> {
    let dir = std::path::Path::new(out_dir);
    let target = |extension: &str| dir.join(format!("{base}.{extension}"));
    let write = |path: std::path::PathBuf, contents: &[u8]| -> Result<(), String> {
        std::fs::write(&path, contents)
            .map_err(|error| format!("cannot write '{}': {error}", path.display()))
    };
    match classify_output(bytes) {
        OutputKind::Assembly => {
            let text = std::str::from_utf8(bytes).expect("assembly output is UTF-8");
            let asm_path = target("asm");
            write(asm_path.clone(), bytes)?;
            let assembled = parse_assembly(text).expect("assembly output parses");
            let mce_path = target("mce");
            write(mce_path.clone(), &encode_mce(&assembled))?;
            Ok(vec![asm_path, mce_path])
        }
        OutputKind::Mce => {
            let mce_path = target("mce");
            write(mce_path.clone(), bytes)?;
            Ok(vec![mce_path])
        }
        OutputKind::Raw => {
            let out_path = target("out");
            write(out_path.clone(), bytes)?;
            Ok(vec![out_path])
        }
    }
}

/// 结果 JSON 的目标路径：显式 `--output` 优先，其次 out-dir 默认的
/// `<DIR>/<base>.result.json`；两者都未给时返回 None（写宿主输出）。
pub fn result_json_path(request: &RunRequest) -> Option<std::path::PathBuf> {
    if let Some(path) = request.output.as_deref() {
        return Some(std::path::PathBuf::from(path));
    }
    request
        .out_dir
        .as_deref()
        .map(|dir| std::path::Path::new(dir).join(format!("{}.result.json", out_base(request))))
}

/// run/./ 命令的选项解析；资源参数在 Shell 内被拒绝。
fn parse_run_options<'a, I>(tokens: I) -> Result<RunRequest, String>
where
    I: Iterator<Item = &'a str>,
{
    let mut request = RunRequest::default();
    let mut tokens = tokens.peekable();
    while let Some(token) = tokens.next() {
        let mut take_value = |name: &str| -> Result<String, String> {
            tokens
                .next()
                .map(str::to_string)
                .ok_or_else(|| format!("{name} requires a file path"))
        };
        match token {
            "--stdin" => request.stdin = Some(take_value("--stdin")?),
            "--stdout" => request.stdout = Some(take_value("--stdout")?),
            "--output" => request.output = Some(take_value("--output")?),
            "--out-dir" => request.out_dir = Some(take_value("--out-dir")?),
            "--map" => request.map = Some(take_value("--map")?),
            "--trace" => request.trace = Some(take_value("--trace")?),
            "--all-variables" => request.all_variables = true,
            "--memory-words" | "--max-steps" => {
                return Err(format!(
                    "'{token}' must be given when starting minivm (before the prompt)"
                ));
            }
            other => return Err(format!("unknown option '{other}'")),
        }
    }
    Ok(request)
}

const SHELL_HELP: &str = "\
minivm interactive shell (cminus-reg-v1)

COMMANDS:
    run program[.asm|.mce] [OPTIONS]   load and execute a target program
    ./program.mce [OPTIONS]            same, without the run keyword
    assemble input.asm output.mce      assemble text assembly into MCE
    help                               print this help
    exit                               leave the shell

OPTIONS (for run and ./):
    --stdin FILE      read program input bytes from FILE (recommended for
                      programs that use read_byte; the shell's own input
                      and program input cannot safely share the console)
    --stdout FILE     write program output bytes to FILE instead of the
                      terminal (keeps raw writeb bytes separate)
    --output FILE     write the VM result JSON to FILE (default: shown here,
                      or <DIR>/<base>.result.json with --out-dir)
    --out-dir DIR     organize program output under DIR: program stdout is
                      captured and named by content (assembly -> <base>.asm
                      plus an assembled <base>.mce, MCE -> <base>.mce,
                      anything else -> <base>.out); the result JSON goes to
                      <DIR>/<base>.result.json instead of the terminal.
                      <base> is the --stdin FILE stem, else the program
                      path stem. Explicit --stdout/--output win over these
                      defaults and may combine with --out-dir
    --map FILE        source mapping file (program.map.json)
    --trace FILE      write execution trace as JSONL to FILE
    --all-variables   also report variables outside main's outer scope

Memory size and step limit are fixed at startup:
    minivm [--memory-words N] [--max-steps N]
";

/// 运行交互 Shell：从 `input` 逐行读命令，向 `output` 写提示符与结果；
/// 遇到 EOF 或 exit/quit 结束（返回 Ok）。命令失败打印错误并继续。
pub fn run_shell(
    runner: &Runner,
    input: &mut dyn std::io::BufRead,
    output: &mut dyn Write,
) -> Result<(), String> {
    writeln!(
        output,
        "minivm interactive shell (cminus-reg-v1). Type 'help' for commands."
    )
    .map_err(|error| error.to_string())?;
    loop {
        write!(output, "{PROMPT}").map_err(|error| error.to_string())?;
        output.flush().map_err(|error| error.to_string())?;
        let mut line = String::new();
        match input.read_line(&mut line) {
            Ok(0) => return Ok(()), // EOF：安静结束
            Ok(_) => {}
            Err(error) => return Err(format!("cannot read command input: {error}")),
        }
        let line = line.trim();
        if line.is_empty() {
            continue;
        }
        let mut tokens = line.split_whitespace();
        let command = tokens.next().expect("non-empty line has a token");
        match command {
            "exit" | "quit" => return Ok(()),
            "help" => {
                write!(output, "{SHELL_HELP}").map_err(|error| error.to_string())?;
            }
            "run" => match tokens.next() {
                Some(path) => match parse_run_options(tokens) {
                    Ok(mut request) => {
                        request.path = path.to_string();
                        let _ = shell_run(runner, request, output);
                    }
                    Err(message) => {
                        writeln!(output, "minivm: error: {message}")
                            .map_err(|error| error.to_string())?;
                    }
                },
                None => {
                    writeln!(output, "minivm: error: 'run' requires a program file")
                        .map_err(|error| error.to_string())?;
                }
            },
            "assemble" => {
                let operands: Vec<&str> = tokens.collect();
                if operands.len() != 2 {
                    writeln!(
                        output,
                        "minivm: error: 'assemble' requires an input .asm and an output .mce"
                    )
                    .map_err(|error| error.to_string())?;
                } else {
                    match assemble_file(operands[0], operands[1]) {
                        Ok(assembly) => {
                            let bytes = std::fs::metadata(operands[1])
                                .map(|meta| meta.len())
                                .unwrap_or(0);
                            writeln!(
                                output,
                                "assembled '{}' -> '{}' ({} entries, {} variables, {} bytes)",
                                operands[0],
                                operands[1],
                                assembly.entries.len(),
                                assembly.variables.len(),
                                bytes
                            )
                            .map_err(|error| error.to_string())?;
                        }
                        Err(error) => {
                            writeln!(output, "minivm: error: {error}")
                                .map_err(|error| error.to_string())?;
                        }
                    }
                }
            }
            _ if command.starts_with("./") || command.ends_with(".mce") => {
                match parse_run_options(tokens) {
                    Ok(mut request) => {
                        request.path = command.to_string();
                        let _ = shell_run(runner, request, output);
                    }
                    Err(message) => {
                        writeln!(output, "minivm: error: {message}")
                            .map_err(|error| error.to_string())?;
                    }
                }
            }
            _ => {
                writeln!(
                    output,
                    "minivm: error: unknown command '{command}' (try 'help')"
                )
                .map_err(|error| error.to_string())?;
            }
        }
        output.flush().map_err(|error| error.to_string())?;
    }
}

/// Shell 内执行程序：打印结果与错误定位；任何失败都已转为输出，不向上传播。
fn shell_run(runner: &Runner, request: RunRequest, output: &mut dyn Write) -> Option<RunOutcome> {
    match runner.execute(&request, output) {
        Ok(report) => {
            if let Some(error) = &report.outcome.error {
                let _ = writeln!(
                    output,
                    "minivm: {} (after {} steps)",
                    error_location_line(&request.path, &report.result_json, error),
                    error.steps
                );
            }
            Some(report)
        }
        Err(message) => {
            let _ = writeln!(output, "minivm: error: {message}");
            None
        }
    }
}

/// 依结果 JSON 中的位置（含映射文件时的源文件行列）格式化错误行。
fn error_location_line(
    path: &str,
    result_json: &serde_json::Value,
    error: &crate::machine::ExecError,
) -> String {
    let location = &result_json["error"]["location"];
    let file = location["file"].as_str().unwrap_or(path);
    let line = location["line"].as_u64().unwrap_or(error.asm_line as u64);
    let column = location["column"].as_u64();
    match column {
        Some(column) => format!(
            "{} at {}:{}:{}: {}",
            error.kind, file, line, column, error.message
        ),
        None => format!("{} at {}:{}: {}", error.kind, file, line, error.message),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::machine::Status;
    use std::io::Cursor;

    fn test_runner() -> Runner {
        Runner {
            memory_words: 1024,
            max_steps: 1_000_000,
            inherit_stdio: false,
        }
    }

    /// 独立临时目录（避免与并行测试或仓库文件冲突）。
    fn temp_dir(name: &str) -> std::path::PathBuf {
        let dir =
            std::env::temp_dir().join(format!("minivm-shell-test-{}-{}", name, std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).expect("create temp dir");
        dir
    }

    const ADD_ONE_ASM: &str = ".target cminus-reg-v1\n.int v1\nmain:\n    movn 41, r1\n    movn 1, r2\n    add r1, r2, r3\n    store r3, [v1]\n    halt\n";

    const CAT_ASM: &str = ".target cminus-reg-v1\n.int v1\nmain:\n    readb r1\n    store r1, [v1]\n    writeb r1\n    halt\n";

    #[test]
    fn shell_runs_scripted_commands_in_sequence() {
        let dir = temp_dir("sequence");
        let asm_path = dir.join("add.asm");
        let mce_path = dir.join("add.mce");
        std::fs::write(&asm_path, ADD_ONE_ASM).unwrap();
        let script = format!(
            "help\nassemble {} {}\n{}\nrun {}\nexit\n",
            asm_path.display(),
            mce_path.display(),
            mce_path.display(),
            asm_path.display(),
        );
        let mut input = Cursor::new(script.into_bytes());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        let text = String::from_utf8(output).unwrap();
        // 帮助、装配成功、两条执行路径的结果 JSON 均出现。
        assert!(text.contains("COMMANDS:"));
        assert!(text.contains("assembled"));
        let json_count = text.matches("\"status\": \"ok\"").count();
        assert_eq!(json_count, 2, "unexpected output:\n{text}");
        assert!(text.contains("\"value\": 42"));
        // 每条命令后都有提示符。
        assert!(text.matches(PROMPT).count() >= 5);
    }

    #[test]
    fn shell_continues_after_command_errors() {
        let dir = temp_dir("errors");
        let asm_path = dir.join("add.asm");
        std::fs::write(&asm_path, ADD_ONE_ASM).unwrap();
        let script = format!(
            "bogus-command\nassemble\nassemble missing.asm out.mce\nrun {}\n./{}\nrun {}\nexit\n",
            dir.join("nope.asm").display(),
            dir.join("missing.mce").display(),
            asm_path.display(),
        );
        let mut input = Cursor::new(script.into_bytes());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        let text = String::from_utf8(output).unwrap();
        assert!(text.contains("unknown command 'bogus-command'"));
        assert!(text.contains("'assemble' requires an input .asm and an output .mce"));
        assert!(text.contains("cannot read"));
        // "./" 前缀路径按直接执行调度（报它自己的加载错误，而不是 unknown command）。
        let mce_error_line = text
            .lines()
            .find(|line| line.contains("cannot read") && line.contains("missing.mce"))
            .expect("./ dispatch should attempt to load the path");
        assert!(mce_error_line.contains("./") || mce_error_line.contains("missing.mce"));
        // 失败后仍在提示符处继续，最后一条 run 成功。
        assert!(text.matches(PROMPT).count() >= 6);
        assert!(text.contains("\"value\": 42"));
        // EOF 也安静退出（无 exit 命令）。
        let mut input = Cursor::new(b"help\n".to_vec());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        assert!(String::from_utf8(output).unwrap().contains("COMMANDS:"));
    }

    #[test]
    fn shell_rejects_resource_options_inside_shell() {
        let dir = temp_dir("resources");
        let asm_path = dir.join("add.asm");
        std::fs::write(&asm_path, ADD_ONE_ASM).unwrap();
        let script = format!("run {} --memory-words 8\nexit\n", asm_path.display());
        let mut input = Cursor::new(script.into_bytes());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        let text = String::from_utf8(output).unwrap();
        assert!(text.contains("must be given when starting minivm"));
    }

    #[test]
    fn shell_run_connects_program_stdio_to_files() {
        let dir = temp_dir("stdio");
        let asm_path = dir.join("cat.asm");
        let mce_path = dir.join("cat.mce");
        let input_path = dir.join("in.bin");
        let output_path = dir.join("out.bin");
        let result_path = dir.join("result.json");
        std::fs::write(&asm_path, CAT_ASM).unwrap();
        std::fs::write(
            &mce_path,
            crate::mce::encode_mce(&parse_assembly(CAT_ASM).unwrap()),
        )
        .unwrap();
        std::fs::write(&input_path, b"Z").unwrap();
        let script = format!(
            "{} --stdin {} --stdout {} --output {}\nexit\n",
            mce_path.display(),
            input_path.display(),
            output_path.display(),
            result_path.display()
        );
        let mut input = Cursor::new(script.into_bytes());
        let mut host: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut host).expect("shell failed");
        // 程序字节进入 --stdout 文件，VM 结果 JSON 进入 --output 文件，互不混淆。
        assert_eq!(std::fs::read(&output_path).unwrap(), b"Z");
        let result: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&result_path).unwrap()).unwrap();
        assert_eq!(result["status"], "ok");
        assert_eq!(result["variables"][0]["value"], 90);
        // 宿主输出里没有结果 JSON（被 --output 收走）。
        assert!(!String::from_utf8(host).unwrap().contains("\"status\""));
    }

    #[test]
    fn shell_run_missing_stdin_file_reports_and_continues() {
        let dir = temp_dir("bad-stdio");
        let asm_path = dir.join("cat.asm");
        std::fs::write(&asm_path, CAT_ASM).unwrap();
        let script = format!(
            "run {} --stdin {}\nrun {}\nexit\n",
            asm_path.display(),
            dir.join("missing.bin").display(),
            asm_path.display()
        );
        let mut input = Cursor::new(script.into_bytes());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        let text = String::from_utf8(output).unwrap();
        assert!(text.contains("cannot open program stdin"));
        // 后续命令照常执行（程序从空输入读 EOF，写出 -1 字节会越界报错）。
        assert!(text.contains("byte-out-of-range"));
        assert!(text.matches(PROMPT).count() >= 3);
    }

    #[test]
    fn shell_executes_mce_with_runtime_error_and_location() {
        let dir = temp_dir("mce-error");
        let asm_path = dir.join("divz.asm");
        let mce_path = dir.join("divz.mce");
        std::fs::write(
            &asm_path,
            ".target cminus-reg-v1\nmain:\n    movn 1, r1\n    movn 0, r2\n    div r1, r2, r3\n    halt\n",
        )
        .unwrap();
        assemble_file(asm_path.to_str().unwrap(), mce_path.to_str().unwrap()).unwrap();
        // 绝对路径 + .mce 后缀同样免 run 关键字直接执行。
        let script = format!("{}\nexit\n", mce_path.display());
        let mut input = Cursor::new(script.into_bytes());
        let mut output: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut output).expect("shell failed");
        let text = String::from_utf8(output).unwrap();
        assert!(text.contains("\"status\": \"runtime-error\""));
        assert!(text.contains("divide-by-zero"));
        assert!(text.contains("(after 3 steps)"));
    }

    #[test]
    fn runner_load_program_detects_format_by_extension() {
        let dir = temp_dir("loader");
        let asm_path = dir.join("add.asm");
        let mce_path = dir.join("add.mce");
        std::fs::write(&asm_path, ADD_ONE_ASM).unwrap();
        assemble_file(asm_path.to_str().unwrap(), mce_path.to_str().unwrap()).unwrap();
        let runner = test_runner();
        let from_asm = runner
            .load_program(asm_path.to_str().unwrap())
            .expect("asm load failed");
        let from_mce = runner
            .load_program(mce_path.to_str().unwrap())
            .expect("mce load failed");
        assert_eq!(from_asm.entries, from_mce.entries);
        // 坏的 MCE 字节走 MCE 错误路径。
        std::fs::write(&mce_path, b"NOPE").unwrap();
        let error = runner.load_program(mce_path.to_str().unwrap()).unwrap_err();
        assert!(error.message().contains("magic"));
    }

    #[test]
    fn runner_executes_mce_outcome_matches_asm() {
        let dir = temp_dir("equivalence");
        let asm_path = dir.join("add.asm");
        let mce_path = dir.join("add.mce");
        std::fs::write(&asm_path, ADD_ONE_ASM).unwrap();
        assemble_file(asm_path.to_str().unwrap(), mce_path.to_str().unwrap()).unwrap();
        let runner = test_runner();
        let mut host: Vec<u8> = Vec::new();
        let mut request = RunRequest {
            path: asm_path.to_str().unwrap().to_string(),
            ..RunRequest::default()
        };
        let asm_outcome = runner.execute(&request, &mut host).unwrap().outcome;
        request.path = mce_path.to_str().unwrap().to_string();
        let mce_outcome = runner.execute(&request, &mut host).unwrap().outcome;
        assert_eq!(asm_outcome.status, Status::Ok);
        assert_eq!(asm_outcome.steps, mce_outcome.steps);
        assert_eq!(asm_outcome.variables, mce_outcome.variables);
        assert_eq!(asm_outcome.error, mce_outcome.error);
    }

    /// 生成把 payload 字节逐个 `writeb` 写出的目标程序（用于测试 out-dir 内容识别）。
    fn emitter_asm(payload: &[u8]) -> String {
        let mut source = String::from(".target cminus-reg-v1\nmain:\n");
        for byte in payload {
            source.push_str(&format!("    movn {byte}, r1\n    writeb r1\n"));
        }
        source.push_str("    halt\n");
        source
    }

    fn emitter_request(dir: &std::path::Path, name: &str, payload: &[u8]) -> RunRequest {
        let asm_path = dir.join(format!("{name}.asm"));
        std::fs::write(&asm_path, emitter_asm(payload)).unwrap();
        RunRequest {
            path: asm_path.to_str().unwrap().to_string(),
            ..RunRequest::default()
        }
    }

    #[test]
    fn out_base_prefers_stdin_stem_and_falls_back_to_program() {
        let request = RunRequest {
            path: "compiler.mce".to_string(),
            stdin: Some("examples/01_basic.mc".to_string()),
            ..RunRequest::default()
        };
        assert_eq!(out_base(&request), "01_basic");
        let request = RunRequest {
            path: "results/compiler.mce".to_string(),
            ..RunRequest::default()
        };
        assert_eq!(out_base(&request), "compiler");
    }

    #[test]
    fn classify_output_detects_assembly_mce_and_raw() {
        assert_eq!(
            classify_output(ADD_ONE_ASM.as_bytes()),
            OutputKind::Assembly
        );
        let mce = encode_mce(&parse_assembly(ADD_ONE_ASM).unwrap());
        assert_eq!(classify_output(&mce), OutputKind::Mce);
        // 非汇编文本与非 UTF-8 字节按普通输出处理，不制造运行时状态。
        assert_eq!(classify_output(b"hello, not asm\n"), OutputKind::Raw);
        assert_eq!(classify_output(b"\xff\x00\x01"), OutputKind::Raw);
        assert_eq!(classify_output(b""), OutputKind::Raw);
    }

    #[test]
    fn out_dir_generates_asm_mce_and_result_json() {
        let dir = temp_dir("outdir-asm");
        let out_dir = dir.join("results").join("01_basic");
        let stdin_path = dir.join("01_basic.mc");
        std::fs::write(&stdin_path, "int main(void) { return 0; }\n").unwrap();
        let mut request = emitter_request(&dir, "compiler", ADD_ONE_ASM.as_bytes());
        request.stdin = Some(stdin_path.to_str().unwrap().to_string());
        request.out_dir = Some(out_dir.to_str().unwrap().to_string());

        let runner = test_runner();
        let mut host: Vec<u8> = Vec::new();
        let report = runner.execute(&request, &mut host).unwrap();
        assert_eq!(report.outcome.status, Status::Ok);

        // .asm 与程序 stdout 字节一致，.mce 可解码为同一汇编。
        let asm_path = out_dir.join("01_basic.asm");
        let mce_path = out_dir.join("01_basic.mce");
        let result_path = out_dir.join("01_basic.result.json");
        assert_eq!(std::fs::read(&asm_path).unwrap(), ADD_ONE_ASM.as_bytes());
        let decoded = decode_mce(&std::fs::read(&mce_path).unwrap()).unwrap();
        let expected = parse_assembly(ADD_ONE_ASM).unwrap();
        assert_eq!(decoded.entries, expected.entries);
        assert_eq!(decoded.variables, expected.variables);
        // 结果 JSON 落盘且状态正确，宿主输出不再倾倒结果 JSON。
        let result: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&result_path).unwrap()).unwrap();
        assert_eq!(result["status"], "ok");
        assert!(result["steps"].as_u64().unwrap() > 0);
        assert!(!String::from_utf8(host).unwrap().contains("\"status\""));
    }

    #[test]
    fn out_dir_mce_output_is_named_mce_without_asm() {
        let dir = temp_dir("outdir-mce");
        let out_dir = dir.join("out");
        let payload = encode_mce(&parse_assembly(ADD_ONE_ASM).unwrap());
        let request = RunRequest {
            out_dir: Some(out_dir.to_str().unwrap().to_string()),
            ..emitter_request(&dir, "compiler", &payload)
        };
        let runner = test_runner();
        let mut host: Vec<u8> = Vec::new();
        runner.execute(&request, &mut host).unwrap();
        // base 回退到程序路径 stem；合法 MCE 只写 .mce。
        let mce_path = out_dir.join("compiler.mce");
        let decoded = decode_mce(&std::fs::read(&mce_path).unwrap()).unwrap();
        let expected = parse_assembly(ADD_ONE_ASM).unwrap();
        assert_eq!(decoded.entries, expected.entries);
        assert_eq!(decoded.variables, expected.variables);
        assert!(!mce_path.with_extension("asm").exists());
        assert!(!mce_path.with_extension("out").exists());
        assert!(out_dir.join("compiler.result.json").exists());
    }

    #[test]
    fn out_dir_non_assembly_output_is_named_out() {
        let dir = temp_dir("outdir-raw");
        let out_dir = dir.join("out");
        let request = RunRequest {
            out_dir: Some(out_dir.to_str().unwrap().to_string()),
            ..emitter_request(&dir, "compiler", b"plain output\x00\xff")
        };
        let runner = test_runner();
        let mut host: Vec<u8> = Vec::new();
        runner.execute(&request, &mut host).unwrap();
        let out_path = out_dir.join("compiler.out");
        assert_eq!(std::fs::read(&out_path).unwrap(), b"plain output\x00\xff");
        assert!(!out_path.with_extension("asm").exists());
        assert!(!out_path.with_extension("mce").exists());
        assert!(out_dir.join("compiler.result.json").exists());
        assert!(!String::from_utf8(host).unwrap().contains("\"status\""));
    }

    #[test]
    fn explicit_stdout_and_output_override_out_dir_defaults() {
        let dir = temp_dir("outdir-override");
        let out_dir = dir.join("out");
        let stdout_path = dir.join("explicit.asm");
        let output_path = dir.join("explicit.result.json");
        let mut request = RunRequest {
            out_dir: Some(out_dir.to_str().unwrap().to_string()),
            stdout: Some(stdout_path.to_str().unwrap().to_string()),
            output: Some(output_path.to_str().unwrap().to_string()),
            ..emitter_request(&dir, "compiler", ADD_ONE_ASM.as_bytes())
        };
        request.stdin = Some(dir.join("input.txt").to_str().unwrap().to_string());
        std::fs::write(dir.join("input.txt"), b"").unwrap();
        let runner = test_runner();
        let mut host: Vec<u8> = Vec::new();
        runner.execute(&request, &mut host).unwrap();
        // 显式 --stdout/--output 优先：程序字节与结果 JSON 都在指定位置。
        assert_eq!(std::fs::read(&stdout_path).unwrap(), ADD_ONE_ASM.as_bytes());
        let result: serde_json::Value =
            serde_json::from_slice(&std::fs::read(&output_path).unwrap()).unwrap();
        assert_eq!(result["status"], "ok");
        // out-dir 里不生成按内容命名的文件，也不生成默认结果 JSON。
        assert!(!out_dir.join("input.asm").exists());
        assert!(!out_dir.join("input.mce").exists());
        assert!(!out_dir.join("input.out").exists());
        assert!(!out_dir.join("input.result.json").exists());
    }

    #[test]
    fn shell_run_accepts_out_dir_option() {
        let dir = temp_dir("outdir-shell");
        let out_dir = dir.join("results").join("02_logic");
        let stdin_path = dir.join("02_logic.mc");
        std::fs::write(&stdin_path, "int main(void) { return 0; }\n").unwrap();
        let emitter_path = dir.join("compiler.asm");
        std::fs::write(&emitter_path, emitter_asm(ADD_ONE_ASM.as_bytes())).unwrap();
        let script = format!(
            "run {} --stdin {} --out-dir {}\nexit\n",
            emitter_path.display(),
            stdin_path.display(),
            out_dir.display()
        );
        let mut input = Cursor::new(script.into_bytes());
        let mut host: Vec<u8> = Vec::new();
        run_shell(&test_runner(), &mut input, &mut host).expect("shell failed");
        // Shell 的 run 同样解析 --out-dir：三类文件齐全，宿主输出无结果 JSON。
        assert!(out_dir.join("02_logic.asm").exists());
        assert!(out_dir.join("02_logic.mce").exists());
        assert!(out_dir.join("02_logic.result.json").exists());
        assert!(!String::from_utf8(host).unwrap().contains("\"status\""));
    }
}
