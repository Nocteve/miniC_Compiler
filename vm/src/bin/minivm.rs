//! minivm 命令行：加载并执行 cminus-reg-v1 目标程序（文本 .asm 或 MCE）。
//!
//! ```text
//! minivm program.asm|program.mce \
//!   [--map program.map.json] [--output program.result.json] \
//!   [--trace program.trace.jsonl] [--max-steps 1000000000] \
//!   [--memory-words 16777216] [--stdin FILE] [--stdout FILE] \
//!   [--out-dir DIR] [--all-variables]
//!
//! minivm assemble input.asm output.mce
//!
//! minivm [--memory-words N] [--max-steps N]     # 无程序参数：进入交互 Shell
//! ```
//!
//! 交互 Shell（提示符 `minivm>`）：run program.asm、./program.mce、
//! assemble input.asm output.mce、help、exit；命令失败回到提示符。
//!
//! `--out-dir DIR` 自动建目录并按内容识别程序 stdout：合法文本汇编写
//! `<base>.asm` 并额外装配 `<base>.mce`，合法 MCE 写 `<base>.mce`，
//! 其余写 `<base>.out`；结果 JSON 默认写 `<DIR>/<base>.result.json`。
//! `base` 取 `--stdin FILE` 的文件 stem，未给 `--stdin` 时取程序路径
//! stem。显式 `--stdout`/`--output` 优先于 out-dir 默认值，可共存。
//!
//! 退出状态（架构文档 6.4）：0 正常；1 MiniC 运行时错误；
//! 2 命令行、目标代码或文件错误；3 超过执行步数限制。
//!
//! 程序用 `writeb` 输出原始字节时，宿主的 result JSON 默认也写到 stdout；
//! 用 `--output result.json` 可将两者分离；`--stdout FILE` 把程序字节单独
//! 写入文件，与 `--output`（VM 结果 JSON）严格区分。

use minivm::machine::{Memory, Status};
use minivm::result::build_load_error_json;
use minivm::shell::{assemble_file, result_json_path, run_shell, RunRequest, Runner};
use std::io::Write;
use std::process::ExitCode;

const USAGE: &str = "\
minivm — MiniC register-target virtual machine (cminus-reg-v1)

USAGE:
    minivm <program.asm|program.mce> [OPTIONS]   execute a target program
    minivm assemble <input.asm> <output.mce>     assemble text assembly into MCE
    minivm [OPTIONS]                             interactive shell (no program)

OPTIONS:
    --map <FILE>         source mapping file (program.map.json)
    --output <FILE>      write result JSON to FILE (default: stdout);
                         use this to separate host output from raw
                         program bytes produced by writeb
    --trace <FILE>       write execution trace as JSONL to FILE
    --stdin <FILE>       read program input bytes from FILE
    --stdout <FILE>      write program output bytes to FILE (instead of
                         the terminal); distinct from --output
    --out-dir <DIR>      organize program output under DIR: captured stdout
                         is named by content (assembly -> <base>.asm plus an
                         assembled <base>.mce, MCE -> <base>.mce, anything
                         else -> <base>.out) and the result JSON defaults to
                         <DIR>/<base>.result.json instead of stdout; <base>
                         is the --stdin FILE stem, else the program path stem;
                         explicit --stdout/--output take precedence
    --max-steps <N>      maximum executed instructions (default: 1000000000)
    --memory-words <N>   linear memory size in 32-bit words
                         (default: 16777216, i.e. 64 MiB; must be positive)
    --all-variables      also report variables outside main's outer scope
    -h, --help           print this help

INTERACTIVE SHELL (prompt 'minivm> '):
    run program[.asm|.mce] [OPTIONS]   execute a target program
    ./program.mce [OPTIONS]            same, without the run keyword
    assemble input.asm output.mce      assemble text assembly into MCE
    help / exit

    In the shell, --stdin/--stdout/--output/--out-dir/--map/--trace/
    --all-variables are accepted by run and ./; memory size and step limit
    are fixed at startup. Programs that read from the console should use
    --stdin FILE.
";

#[derive(Debug)]
enum Mode {
    Batch(RunRequest),
    Assemble { input: String, output: String },
    Interactive,
}

#[derive(Debug)]
struct Cli {
    mode: Mode,
    max_steps: u64,
    memory_words: usize,
}

fn parse_memory_words(text: &str) -> Result<usize, String> {
    let words: usize = text
        .parse()
        .map_err(|_| format!("invalid --memory-words value '{text}'"))?;
    if words == 0 {
        return Err("--memory-words must be a positive number of words".to_string());
    }
    // 预分配一次以尽早拒绝分配失败，执行阶段会重建同样大小的内存。
    Memory::try_new(words)
        .map_err(|message| format!("invalid --memory-words value '{text}': {message}"))?;
    Ok(words)
}

fn parse_args(args: &[String]) -> Result<Cli, String> {
    let mut request = RunRequest::default();
    let mut program: Option<String> = None;
    let mut assemble_mode = false;
    let mut assemble_input: Option<String> = None;
    let mut assemble_output: Option<String> = None;
    let mut max_steps = minivm::assembly::DEFAULT_MAX_STEPS;
    let mut memory_words = minivm::machine::DEFAULT_MEMORY_WORDS;
    let mut index = 0;
    while index < args.len() {
        match args[index].as_str() {
            "--map" => {
                index += 1;
                request.map = Some(args.get(index).ok_or("--map requires a file path")?.clone());
            }
            "--output" => {
                index += 1;
                request.output = Some(
                    args.get(index)
                        .ok_or("--output requires a file path")?
                        .clone(),
                );
            }
            "--trace" => {
                index += 1;
                request.trace = Some(
                    args.get(index)
                        .ok_or("--trace requires a file path")?
                        .clone(),
                );
            }
            "--stdin" => {
                index += 1;
                request.stdin = Some(
                    args.get(index)
                        .ok_or("--stdin requires a file path")?
                        .clone(),
                );
            }
            "--stdout" => {
                index += 1;
                request.stdout = Some(
                    args.get(index)
                        .ok_or("--stdout requires a file path")?
                        .clone(),
                );
            }
            "--out-dir" => {
                index += 1;
                request.out_dir = Some(
                    args.get(index)
                        .ok_or("--out-dir requires a directory path")?
                        .clone(),
                );
            }
            "--max-steps" => {
                index += 1;
                let text = args.get(index).ok_or("--max-steps requires a number")?;
                max_steps = text
                    .parse()
                    .map_err(|_| format!("invalid --max-steps value '{text}'"))?;
            }
            "--memory-words" => {
                index += 1;
                let text = args.get(index).ok_or("--memory-words requires a number")?;
                memory_words = parse_memory_words(text)?;
            }
            "--all-variables" => request.all_variables = true,
            "-h" | "--help" => return Err("help".to_string()),
            other if other.starts_with("--") => {
                return Err(format!("unknown option '{other}'"));
            }
            "assemble" if !assemble_mode && program.is_none() => assemble_mode = true,
            other => {
                if assemble_mode {
                    if assemble_input.is_none() {
                        assemble_input = Some(other.to_string());
                    } else if assemble_output.is_none() {
                        assemble_output = Some(other.to_string());
                    } else {
                        return Err(format!("unexpected extra argument '{other}'"));
                    }
                } else if program.is_some() {
                    return Err(format!("unexpected extra argument '{other}'"));
                } else {
                    program = Some(other.to_string());
                }
            }
        }
        index += 1;
    }
    let mode = if assemble_mode {
        // run 选项（map/output/trace/stdin/stdout/out-dir/all-variables）只对程序执行有意义，
        // assemble 与交互模式不得静默忽略它们。
        reject_unused_run_options(&request, "assemble")?;
        Mode::Assemble {
            input: assemble_input.ok_or("assemble requires an input .asm and an output .mce")?,
            output: assemble_output.ok_or("assemble requires an input .asm and an output .mce")?,
        }
    } else if let Some(path) = program {
        request.path = path;
        Mode::Batch(request)
    } else {
        reject_unused_run_options(&request, "interactive")?;
        Mode::Interactive
    };
    Ok(Cli {
        mode,
        max_steps,
        memory_words,
    })
}

fn reject_unused_run_options(request: &RunRequest, mode: &str) -> Result<(), String> {
    let mut unused: Vec<&str> = Vec::new();
    if request.map.is_some() {
        unused.push("--map");
    }
    if request.output.is_some() {
        unused.push("--output");
    }
    if request.trace.is_some() {
        unused.push("--trace");
    }
    if request.stdin.is_some() {
        unused.push("--stdin");
    }
    if request.stdout.is_some() {
        unused.push("--stdout");
    }
    if request.out_dir.is_some() {
        unused.push("--out-dir");
    }
    if request.all_variables {
        unused.push("--all-variables");
    }
    if !unused.is_empty() {
        return Err(format!(
            "{mode} mode does not accept {} (they require a program file: \
             minivm <program.asm|program.mce> [OPTIONS])",
            unused.join(", ")
        ));
    }
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let cli = match parse_args(&args) {
        Ok(cli) => cli,
        Err(message) => {
            if message == "help" {
                print!("{USAGE}");
                return ExitCode::SUCCESS;
            }
            eprintln!("minivm: error: {message}\n");
            eprint!("{USAGE}");
            return ExitCode::from(2);
        }
    };

    match cli.mode {
        Mode::Assemble { input, output } => match assemble_file(&input, &output) {
            Ok(assembly) => {
                println!(
                    "assembled '{}' -> '{}' ({} entries, {} variables)",
                    input,
                    output,
                    assembly.entries.len(),
                    assembly.variables.len()
                );
                ExitCode::SUCCESS
            }
            Err(error) => {
                eprintln!("minivm: target code error in '{input}': {error}");
                ExitCode::from(Status::TargetError.exit_code())
            }
        },
        Mode::Interactive => {
            let runner = Runner {
                memory_words: cli.memory_words,
                max_steps: cli.max_steps,
                inherit_stdio: true,
            };
            let stdin = std::io::stdin();
            let mut input = stdin.lock();
            let stdout = std::io::stdout();
            let mut output = std::io::BufWriter::new(stdout.lock());
            match run_shell(&runner, &mut input, &mut output) {
                Ok(()) => {
                    let _ = output.flush();
                    ExitCode::SUCCESS
                }
                Err(message) => {
                    let _ = output.flush();
                    eprintln!("minivm: error: {message}");
                    ExitCode::from(2)
                }
            }
        }
        Mode::Batch(request) => {
            let runner = Runner {
                memory_words: cli.memory_words,
                max_steps: cli.max_steps,
                inherit_stdio: true,
            };
            run_batch(&runner, &request)
        }
    }
}

fn run_batch(runner: &Runner, request: &RunRequest) -> ExitCode {
    // 先走加载路径：加载错误沿用原有行为（结果 JSON 写 --output 或 stdout，退出码 2）。
    let assembly = match runner.load_program(&request.path) {
        Ok(assembly) => assembly,
        Err(error) => {
            let result = build_load_error_json(&error.as_load_error());
            match result_json_path(request) {
                Some(path) => {
                    if let Some(parent) = path.parent() {
                        let _ = std::fs::create_dir_all(parent);
                    }
                    let _ = std::fs::write(&path, result.to_string());
                }
                None => {
                    println!("{result}");
                }
            }
            eprintln!("minivm: target code error in '{}': {error}", request.path);
            return ExitCode::from(2);
        }
    };

    let stdout = std::io::stdout();
    let mut host = std::io::BufWriter::new(stdout.lock());
    let report = match runner.execute_loaded(&assembly, request, &mut host) {
        Ok(report) => report,
        Err(message) => {
            let _ = host.flush();
            eprintln!("minivm: error: {message}");
            return ExitCode::from(2);
        }
    };
    let _ = host.flush();

    if let Some(error) = &report.outcome.error {
        let location = &report.result_json["error"]["location"];
        let file = location["file"].as_str().unwrap_or(&request.path);
        let line = location["line"].as_u64().unwrap_or(error.asm_line as u64);
        let column = location["column"].as_u64();
        if let Some(column) = column {
            eprintln!(
                "minivm: {} at {}:{}:{}: {} (after {} steps)",
                error.kind, file, line, column, error.message, error.steps
            );
        } else {
            eprintln!(
                "minivm: {} at {}:{}: {} (after {} steps)",
                error.kind, file, line, error.message, error.steps
            );
        }
    }
    ExitCode::from(report.outcome.status.exit_code())
}

impl Cli {
    #[cfg(test)]
    fn mode_batch(&self) -> Option<&RunRequest> {
        match &self.mode {
            Mode::Batch(request) => Some(request),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn args(text: &str) -> Vec<String> {
        text.split_whitespace()
            .map(|part| part.to_string())
            .collect()
    }

    #[test]
    fn defaults_are_unified_resource_constants() {
        let cli = parse_args(&args("program.asm")).expect("parse failed");
        assert_eq!(cli.memory_words, 16_777_216);
        assert_eq!(cli.max_steps, 1_000_000_000);
        match cli.mode {
            Mode::Batch(request) => assert_eq!(request.path, "program.asm"),
            _ => panic!("expected batch mode"),
        }
    }

    #[test]
    fn no_program_means_interactive_mode() {
        let cli = parse_args(&args("")).expect("parse failed");
        assert!(matches!(cli.mode, Mode::Interactive));
        assert_eq!(cli.memory_words, 16_777_216);
        assert_eq!(cli.max_steps, 1_000_000_000);
        let cli = parse_args(&args("--memory-words 64 --max-steps 5")).expect("parse failed");
        assert!(matches!(cli.mode, Mode::Interactive));
        assert_eq!(cli.memory_words, 64);
        assert_eq!(cli.max_steps, 5);
    }

    #[test]
    fn mce_program_and_stdio_options_parse_in_batch() {
        let cli = parse_args(&args(
            "program.mce --stdin in.bin --stdout out.bin --output r.json --map m.json --trace t.jsonl",
        ))
        .expect("parse failed");
        match cli.mode {
            Mode::Batch(request) => {
                assert_eq!(request.path, "program.mce");
                assert_eq!(request.stdin.as_deref(), Some("in.bin"));
                assert_eq!(request.stdout.as_deref(), Some("out.bin"));
                assert_eq!(request.output.as_deref(), Some("r.json"));
                assert_eq!(request.map.as_deref(), Some("m.json"));
                assert_eq!(request.trace.as_deref(), Some("t.jsonl"));
            }
            _ => panic!("expected batch mode"),
        }
    }

    #[test]
    fn assemble_subcommand_parses() {
        let cli = parse_args(&args("assemble input.asm output.mce")).expect("parse failed");
        match cli.mode {
            Mode::Assemble { input, output } => {
                assert_eq!(input, "input.asm");
                assert_eq!(output, "output.mce");
            }
            _ => panic!("expected assemble mode"),
        }
        // assemble 模式资源参数仍可在启动时给出。
        let cli =
            parse_args(&args("--memory-words 64 assemble a.asm b.mce")).expect("parse failed");
        assert_eq!(cli.memory_words, 64);
        assert!(matches!(cli.mode, Mode::Assemble { .. }));
        // 参数不足报错。
        let error = parse_args(&args("assemble only-input.asm")).unwrap_err();
        assert!(error.contains("assemble requires"));
    }

    #[test]
    fn memory_words_accepts_valid_values() {
        let cli = parse_args(&args("program.asm --memory-words 64")).expect("parse failed");
        assert_eq!(cli.memory_words, 64);
    }

    #[test]
    fn memory_words_rejects_zero() {
        let error = parse_args(&args("program.asm --memory-words 0")).unwrap_err();
        assert!(error.contains("positive"), "got '{error}'");
    }

    #[test]
    fn memory_words_rejects_non_numeric_values() {
        let error = parse_args(&args("program.asm --memory-words abc")).unwrap_err();
        assert!(error.contains("invalid --memory-words"), "got '{error}'");
    }

    #[test]
    fn memory_words_requires_a_value() {
        let error = parse_args(&args("program.asm --memory-words")).unwrap_err();
        assert!(error.contains("requires a number"), "got '{error}'");
    }

    #[test]
    fn existing_options_remain_compatible() {
        let cli = parse_args(&args(
            "program.asm --map m.json --output r.json --trace t.jsonl --max-steps 5 --all-variables",
        ))
        .expect("parse failed");
        assert_eq!(cli.max_steps, 5);
        assert!(cli.mode_batch().is_some());
    }

    #[test]
    fn unknown_option_is_rejected() {
        let error = parse_args(&args("program.asm --frobnicate")).unwrap_err();
        assert!(error.contains("unknown option"), "got '{error}'");
    }

    #[test]
    fn interactive_rejects_run_options_instead_of_ignoring_them() {
        let error = parse_args(&args("--output foo.json")).unwrap_err();
        assert!(
            error.contains("interactive mode does not accept --output"),
            "got '{error}'"
        );
        let error = parse_args(&args("--stdin in.bin --stdout out.bin")).unwrap_err();
        assert!(
            error.contains("--stdin") && error.contains("--stdout"),
            "got '{error}'"
        );
        let error = parse_args(&args("--map m.json --trace t.jsonl --all-variables")).unwrap_err();
        assert!(error.contains("--map"), "got '{error}'");
        // 资源参数在交互启动时仍然合法。
        let cli = parse_args(&args("--memory-words 64 --max-steps 5")).expect("parse failed");
        assert!(matches!(cli.mode, Mode::Interactive));
    }

    #[test]
    fn assemble_rejects_run_options_but_allows_resources() {
        let error = parse_args(&args("assemble a.asm b.mce --trace t.jsonl")).unwrap_err();
        assert!(
            error.contains("assemble mode does not accept --trace"),
            "got '{error}'"
        );
        let error = parse_args(&args("assemble a.asm b.mce --output r.json")).unwrap_err();
        assert!(error.contains("--output"), "got '{error}'");
        // 资源参数允许（对 assemble 无实际意义但不与 run 选项混淆）。
        let cli =
            parse_args(&args("assemble --memory-words 64 a.asm b.mce")).expect("parse failed");
        assert!(matches!(cli.mode, Mode::Assemble { .. }));
        assert_eq!(cli.memory_words, 64);
    }

    #[test]
    fn batch_keeps_all_existing_and_new_options() {
        let cli = parse_args(&args(
            "program.mce --stdin i --stdout o --output r --map m --trace t --max-steps 7 \
             --memory-words 32 --all-variables",
        ))
        .expect("parse failed");
        let request = cli.mode_batch().expect("expected batch mode");
        assert_eq!(request.stdin.as_deref(), Some("i"));
        assert_eq!(request.stdout.as_deref(), Some("o"));
        assert_eq!(request.output.as_deref(), Some("r"));
        assert_eq!(request.map.as_deref(), Some("m"));
        assert_eq!(request.trace.as_deref(), Some("t"));
        assert!(request.all_variables);
        assert_eq!(cli.max_steps, 7);
        assert_eq!(cli.memory_words, 32);
    }

    #[test]
    fn out_dir_parses_in_batch_mode() {
        let cli = parse_args(&args("program.mce --out-dir results/run")).expect("parse failed");
        let request = cli.mode_batch().expect("expected batch mode");
        assert_eq!(request.out_dir.as_deref(), Some("results/run"));
        // --out-dir 可与显式 --stdout/--output 共存（后者优先）。
        let cli = parse_args(&args(
            "program.mce --out-dir d --stdout o.bin --output r.json",
        ))
        .expect("parse failed");
        let request = cli.mode_batch().expect("expected batch mode");
        assert_eq!(request.out_dir.as_deref(), Some("d"));
        assert_eq!(request.stdout.as_deref(), Some("o.bin"));
        assert_eq!(request.output.as_deref(), Some("r.json"));
        // 缺少目录参数报错。
        let error = parse_args(&args("program.mce --out-dir")).unwrap_err();
        assert!(
            error.contains("--out-dir requires a directory path"),
            "got '{error}'"
        );
    }

    #[test]
    fn interactive_and_assemble_reject_out_dir() {
        let error = parse_args(&args("--out-dir results/run")).unwrap_err();
        assert!(
            error.contains("interactive mode does not accept --out-dir"),
            "got '{error}'"
        );
        let error = parse_args(&args("assemble a.asm b.mce --out-dir results/run")).unwrap_err();
        assert!(
            error.contains("assemble mode does not accept --out-dir"),
            "got '{error}'"
        );
    }
}
