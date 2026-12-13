//! minivm 命令行：加载并执行 cminus-reg-v1 目标程序。
//!
//! ```text
//! minivm program.asm \
//!   --map program.map.json \
//!   --output program.result.json \
//!   [--trace program.trace.jsonl] \
//!   [--max-steps 10000000] \
//!   [--memory-words 1048576] \
//!   [--all-variables]
//! ```
//!
//! 退出状态（架构文档 6.4）：0 正常；1 MiniC 运行时错误；
//! 2 命令行、目标代码或文件错误；3 超过执行步数限制。
//!
//! 程序用 `writeb` 输出原始字节时，宿主的 result JSON 默认也写到 stdout；
//! 用 `--output result.json` 可将两者分离，stdout 只保留程序字节。

use minivm::assembly::parse_assembly;
use minivm::machine::{execute_io, ExecOptions, Memory, Status};
use minivm::result::{build_load_error_json, build_result_json, parse_map, trace_jsonl};
use std::process::ExitCode;

const USAGE: &str = "\
minivm — MiniC register-target virtual machine (cminus-reg-v1)

USAGE:
    minivm <program.asm> [OPTIONS]

OPTIONS:
    --map <FILE>         source mapping file (program.map.json)
    --output <FILE>      write result JSON to FILE (default: stdout);
                         use this to separate host output from raw
                         program bytes produced by writeb
    --trace <FILE>       write execution trace as JSONL to FILE
    --max-steps <N>      maximum executed instructions (default: 10000000)
    --memory-words <N>   linear memory size in 32-bit words
                         (default: 1048576, i.e. 4 MiB; must be positive)
    --all-variables      also report variables outside main's outer scope
    -h, --help           print this help
";

#[derive(Debug)]
struct Cli {
    program: String,
    map: Option<String>,
    output: Option<String>,
    trace: Option<String>,
    max_steps: u64,
    memory_words: usize,
    all_variables: bool,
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
    let mut cli = Cli {
        program: String::new(),
        map: None,
        output: None,
        trace: None,
        max_steps: minivm::assembly::DEFAULT_MAX_STEPS,
        memory_words: minivm::machine::DEFAULT_MEMORY_WORDS,
        all_variables: false,
    };
    let mut index = 0;
    while index < args.len() {
        match args[index].as_str() {
            "--map" => {
                index += 1;
                cli.map = Some(args.get(index).ok_or("--map requires a file path")?.clone());
            }
            "--output" => {
                index += 1;
                cli.output = Some(
                    args.get(index)
                        .ok_or("--output requires a file path")?
                        .clone(),
                );
            }
            "--trace" => {
                index += 1;
                cli.trace = Some(
                    args.get(index)
                        .ok_or("--trace requires a file path")?
                        .clone(),
                );
            }
            "--max-steps" => {
                index += 1;
                let text = args.get(index).ok_or("--max-steps requires a number")?;
                cli.max_steps = text
                    .parse()
                    .map_err(|_| format!("invalid --max-steps value '{text}'"))?;
            }
            "--memory-words" => {
                index += 1;
                let text = args.get(index).ok_or("--memory-words requires a number")?;
                cli.memory_words = parse_memory_words(text)?;
            }
            "--all-variables" => cli.all_variables = true,
            "-h" | "--help" => return Err("help".to_string()),
            other if other.starts_with("--") => {
                return Err(format!("unknown option '{other}'"));
            }
            other => {
                if !cli.program.is_empty() {
                    return Err(format!("unexpected extra argument '{other}'"));
                }
                cli.program = other.to_string();
            }
        }
        index += 1;
    }
    if cli.program.is_empty() {
        return Err("missing program file".to_string());
    }
    Ok(cli)
}

fn write_output(path: Option<&str>, text: &str) -> Result<(), String> {
    match path {
        Some(path) => {
            std::fs::write(path, text).map_err(|error| format!("cannot write '{path}': {error}"))
        }
        None => {
            println!("{text}");
            Ok(())
        }
    }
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

    let source = match std::fs::read_to_string(&cli.program) {
        Ok(source) => source,
        Err(error) => {
            eprintln!("minivm: error: cannot read '{}': {error}", cli.program);
            return ExitCode::from(2);
        }
    };

    let assembly = match parse_assembly(&source) {
        Ok(assembly) => assembly,
        Err(error) => {
            eprintln!("minivm: target code error in '{}': {error}", cli.program);
            let result = build_load_error_json(&error);
            let _ = write_output(cli.output.as_deref(), &result.to_string());
            return ExitCode::from(Status::TargetError.exit_code());
        }
    };

    let map = cli
        .map
        .as_deref()
        .map(|path| match std::fs::read_to_string(path) {
            Ok(text) => Some(text),
            Err(error) => {
                eprintln!("minivm: warning: cannot read map '{path}': {error}");
                None
            }
        })
        .and_then(|text| text.and_then(|text| parse_map(&text)));

    let outcome = execute_io(
        &assembly,
        &ExecOptions {
            max_steps: cli.max_steps,
            collect_trace: cli.trace.is_some(),
            memory_words: cli.memory_words,
        },
        &mut minivm::machine::StdinByteInput::new(),
        &mut minivm::machine::StdoutByteOutput::new(),
    );

    if let Some(trace_path) = cli.trace.as_deref() {
        if let Err(error) = std::fs::write(trace_path, trace_jsonl(&outcome.trace)) {
            eprintln!("minivm: error: cannot write '{trace_path}': {error}");
            return ExitCode::from(2);
        }
    }

    let result = build_result_json(&outcome, map.as_ref(), cli.all_variables);
    let text = serde_json::to_string_pretty(&result).expect("result JSON");
    if let Err(error) = write_output(cli.output.as_deref(), &text) {
        eprintln!("minivm: error: {error}");
        return ExitCode::from(2);
    }

    if let Some(error) = &outcome.error {
        let location = &result["error"]["location"];
        let file = location["file"].as_str().unwrap_or(&cli.program);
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

    ExitCode::from(outcome.status.exit_code())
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
    fn memory_words_defaults_to_one_mib_of_words() {
        let cli = parse_args(&args("program.asm")).expect("parse failed");
        assert_eq!(cli.memory_words, 1_048_576);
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
        assert_eq!(cli.map.as_deref(), Some("m.json"));
        assert_eq!(cli.output.as_deref(), Some("r.json"));
        assert_eq!(cli.trace.as_deref(), Some("t.jsonl"));
        assert_eq!(cli.max_steps, 5);
        assert!(cli.all_variables);
    }
}
